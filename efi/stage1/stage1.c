/*
 * gk3boot 第一级：ESP 上的固定路径 \EFI\gk3boot\gk3boot.efi，外层（Visor 或 systemd-boot）经条目
 * loader/entries/gk3-android.conf 启动它。第二级 gk3boot.efi 随 ROM 放在 boot_a / boot_b 镜像（v2 头）的 second 段里，
 * 跟内核一起走 A/B 更新与回退。第一级只做四件事（README §4）：
 *   1. 读 misc 的前 64 KiB，按 GBL 的规则选槽（gk3_s1_select，与第二级不经第一级时同一个函数，同样的提示槽规则：
 *      gk3.hint > GK3 记录里的 last_slot > _a）；
 *   2. 读这一槽 boot_x 的镜像头与 second 段，确认是 gk3boot 第二级（gk3_s2img_check：PE、标记、第一级 ABI）。
 *      不是：在 BCAB 里把这一槽标为不可启动（拒绝启动不带第二级的镜像），重新选槽；
 *   3. 这一槽未标成功、BCB 为空、条目没有 gk3.action / gk3.initrd / gk3.slot、不是观察模式时，先扣一次 tries
 *      （mark_boot_attempt）、写回 BCAB（写后读回），再把 LoaderEntryOneShot 预置为 LoaderEntrySelected：新槽的第二级
 *      开机即卡死、被看门狗复位，外层也回到这里继续扣，扣完回到旧槽，连同旧版第二级。进 recovery、执行端的那一次不扣
 *      （BCB 不为空）；这几种之后又改为启动 Android 的，由第二级扣；
 *   4. 从内存 LoadImage（设备路径是 ESP 上的虚拟路径 \EFI\gk3boot\boot_<x>，第二级的 DeviceHandle 因此是 ESP）、
 *      把选槽结果写进 LoadOptions（gk3_s1_loadopts，第一级 ABI 2）、StartImage。这一份第二级 LoadImage 失败或返回：
 *      这一槽标为不可启动，重新选槽。与槽无关的失败（条目的 options 太长、做不出设备路径等）不标，为这一槽扣的那一次
 *      还回去，走终止路径。
 * 没有可启动的槽（noslot、merging）时不扣、不标，只为执行端加载 active 槽（不行时另一槽）的第二级。BCAB 无效时不写，
 * 加载提示槽（不行时另一槽）的第二级。
 *
 * 都不行：终止路径 —— 屏幕上列出原因，外层支持 LoaderConfigTimeoutOneShot 时写 menu-force 后冷复位（外层显示菜单、
 * 不倒计时），否则 60 秒后关机。第一级不停止 EC 的开机看门狗，没人操作时约 60 秒后平板仍会关机再开机（README §4.4）。
 *
 * 禁止：不显示菜单、不画图、不读按键；ConOut 只在终止路径输出 ASCII 文字；不写 ESP、不写 GK3 记录、不碰 BCB；
 * 写入只限 BCAB（扣 tries 及还回、标不可启动）、LoaderEntryOneShot 与终止路径里的 LoaderConfigTimeoutOneShot；
 * 任何情况下都不返回外层。正常开机（已确认的槽）的 I/O：GPT、misc 64 KiB、boot_x 的头与 second 段各读一次，不写。
 */
#include "gk3efi.h"

#include "gk3bli.h"
#include "gk3disk.h"

#ifndef GK3BOOT_VERSION
#define GK3BOOT_VERSION "dev"
#endif

#define WATCHDOG_SEC 120
#define WATCHDOG_CODE 0x10003          /* 第二级用 0x10002；0x0000–0xFFFF 留给固件 */
#define OPTS_MAX 1024                  /* 交给第二级的 LoadOptions（UCS-2 字符，含 NUL）；第二级按 1024 字节读 */
#define HDR_LEN 4096u                  /* 读 boot_x 的头：v2 头 1660 字节，按 4 KiB 读 */
#define TRIES_MAX 8u                   /* 一次开机里最多试几次（两槽 × 几种失败，加上余量） */

/* postinstall 据此确认这个文件是第一级：二进制里的 ASCII 标记 "gk3boot-stage1 <版本> s1abi=2" */
__attribute__((used)) static const char kMarker[] = "gk3boot-stage1 " GK3BOOT_VERSION " s1abi=2";

static EFI_LOADED_IMAGE_PROTOCOL *self_li;
static gk3_disk disk;
static gk3_part misc, boot_part[2];
static bool boot_open[2];
static char self_why[96];              /* 第一级自己出的问题（LoadedImage、分配内存、读盘） */

static struct {
    int force_slot;                    /* gk3.slot：-1 = 没给 */
    int hint;                          /* gk3.hint：-1 = 没给 */
    bool dedicated;                    /* gk3.action / gk3.initrd：专用条目，不扣 */
    bool observe;                      /* gk3.observe=1：观察模式，不写 */
} opt = {-1, -1, false, false};

static gk3_s1info info;
static uint8_t bc[32], back[32];
static bool bc_dirty;                  /* 内存里的 BCAB 改过（标不可启动、扣 tries），还没写回 */
static unsigned n_tried;

/* 大块的状态放堆上（efi_main 开头 AllocatePool 一次）：gnu-efi 的链接脚本把 .bss 并进 .data、按零写进 PE，
 * 而第一级的 PE 有 64 KiB 的上限 */
static struct s1 {
    CHAR16 opts16[OPTS_MAX];
    char opts[OPTS_MAX];
    struct {                           /* 试过的槽与原因（终止路径逐行列出） */
        unsigned slot;
        char why[100];
    } tried[TRIES_MAX];
} *S;

static void __attribute__((format(printf, 2, 3))) note(unsigned slot, const char *fmt, ...)
{
    va_list ap;
    if (!S || n_tried >= TRIES_MAX)
        return;
    S->tried[n_tried].slot = slot;
    va_start(ap, fmt);
    gk3_vsnprintf(S->tried[n_tried].why, sizeof(S->tried[n_tried].why), fmt, ap);
    va_end(ap);
    n_tried++;
}

/* ------------------------------------------------------------------ 选项 */

/* 以 key 开头的词（空格或制表符分隔）：值拷进 out；没有返回 false */
static bool word_get(const char *s, const char *key, char *out, size_t cap)
{
    size_t kl = gk3_strlen(key);
    for (size_t i = 0; s[i];) {
        size_t e;
        while (s[i] == ' ' || s[i] == '\t')
            i++;
        if (!s[i])
            break;
        for (e = i; s[e] && s[e] != ' ' && s[e] != '\t'; e++)
            ;
        if (e - i >= kl && !gk3_memcmp(s + i, key, kl)) {
            size_t n = 0;
            for (size_t k = i + kl; k < e && n + 1 < cap; k++)
                out[n++] = s[k];
            out[n] = 0;
            return true;
        }
        i = e;
    }
    return false;
}

static int slot_letter(const char *v)
{
    if ((v[0] == 'a' || v[0] == 'b') && !v[1])
        return v[0] - 'a';
    if (v[0] == '_' && (v[1] == 'a' || v[1] == 'b') && !v[2])
        return v[1] - 'a';
    return -1;
}

/* 只认决定"扣不扣、加载哪一槽"的几个；值不合规的交给第二级 fail-open（它照样会看到这些选项），这里按没给处理。
 * 转成 ASCII 时制表符写成空格（gk3_s1_opts_ascii）：gk3_s1_loadopts 把它当作分隔符、以空格转交，第二级看到的键这里
 * 也要看到 */
static void parse_opts(void)
{
    char *o = S->opts, v[16];
    gk3_s1_opts_ascii(self_li->LoadOptions, self_li->LoadOptionsSize / 2, o, OPTS_MAX);
    if (word_get(o, "gk3.slot=", v, sizeof(v)))
        opt.force_slot = slot_letter(v);
    if (word_get(o, "gk3.hint=", v, sizeof(v)))
        opt.hint = slot_letter(v);
    opt.dedicated = word_get(o, "gk3.action=", v, sizeof(v)) || word_get(o, "gk3.initrd=", v, sizeof(v));
    opt.observe = word_get(o, "gk3.observe=", v, sizeof(v)) && v[0] == '1' && !v[1];
}

/* ------------------------------------------------------------------ 盘 */

/* 分区内 [off, off+len) 整段读进新分配的页（一次 ReadBlocks）；*buf 指向 off 处。成功返回 NULL */
static void *read_span(const gk3_part *p, uint64_t off, size_t len, void **pages, size_t *pages_len)
{
    uint32_t bs = disk.dev.block_size;
    uint64_t first = off / bs, last = (off + len + bs - 1) / bs;
    *pages = NULL;
    if (!len || last > p->blocks)
        return NULL;
    *pages_len = (size_t)((last - first) * bs);
    if (!(*pages = gk3_alloc_pages(*pages_len)))
        return NULL;
    if (disk.dev.read(disk.dev.ctx, p->p.first_lba + first, (uint32_t)(last - first), *pages)) {
        gk3_free_pages(*pages, *pages_len);
        *pages = NULL;
        return NULL;
    }
    return (uint8_t *)*pages + (off - first * bs);
}

/* 这一槽 boot_x 的 second 段里的第二级：读头、读 second 段、gk3_s2img_check。成功时 *img / *len 是第二级，
 * *pages / *pages_len 是要释放的页；失败返回原因（静态缓冲）。读不出（I/O）与内容不对一样处理：这一槽用不了。 */
static const char *load_s2(unsigned slot, const uint8_t **img, size_t *len, void **pages, size_t *pages_len,
                           char ver[GK3_S2_VER_MAX + 1])
{
    static char why[100];
    char name[8] = "boot_a";
    void *hp = NULL;
    size_t hl = 0;
    gk3_bootimg b;
    gk3_err e;
    name[5] = (char)('a' + slot);
    *pages = NULL;
    if (!boot_open[slot]) {
        const char *w = gk3_disk_part_open(&disk, name, &boot_part[slot]);
        if (w) {
            gk3_snprintf(why, sizeof(why), "%s: %s", name, w);
            return why;
        }
        boot_open[slot] = true;
    }
    const gk3_part *p = &boot_part[slot];
    const uint8_t *h = read_span(p, 0, HDR_LEN, &hp, &hl);
    if (!h) {
        gk3_snprintf(why, sizeof(why), "%s: read the header: %s", name, gk3_efi_strerror(disk.ctx.last_err));
        return why;
    }
    e = gk3_bootimg_parse(h, HDR_LEN, p->blocks * disk.dev.block_size, &b);
    gk3_free_pages(hp, hl);
    if (e) {
        gk3_snprintf(why, sizeof(why), "%s: header: %s", name, gk3_strerror(e));
        return why;
    }
    if (!b.second_size || b.second_size > GK3_S2IMG_MAX) {
        gk3_snprintf(why, sizeof(why), "%s: no gk3boot in the second section (%u bytes)", name, b.second_size);
        return why;
    }
    const uint8_t *s = read_span(p, b.second_off, b.second_size, pages, pages_len);
    if (!s) {
        gk3_snprintf(why, sizeof(why), "%s: read the second section (%u bytes): %s", name, b.second_size,
                     gk3_efi_strerror(disk.ctx.last_err));
        return why;
    }
    e = gk3_s2img_check(s, b.second_size, ver);
    if (e) {
        gk3_free_pages(*pages, *pages_len);
        *pages = NULL;
        gk3_snprintf(why, sizeof(why), "%s: the second section is not a gk3boot second stage for this first stage (%s)",
                     name, gk3_strerror(e));
        return why;
    }
    *img = s;
    *len = b.second_size;
    return NULL;
}

/* 把内存里的 BCAB 写回 misc（写后读回、CRC 自检）。写不进去返回 false。 */
static bool write_bcab(void)
{
    if (!bc_dirty)
        return true;
    if (gk3_part_write(&disk, &misc, GK3_MISC_BCAB_OFF, bc, 32, back) || gk3_bcab_validate(back))
        return false;
    bc_dirty = false;
    return true;
}

static void bad_slot(unsigned slot, uint8_t why)
{
    if (info.n_bad < GK3_S1_BAD_MAX) {
        info.bad[info.n_bad].slot = (uint8_t)slot;
        info.bad[info.n_bad].why = why;
        info.n_bad++;
    }
    gk3_bcab_set_unbootable(bc, slot);
    bc_dirty = true;
}

/* LoaderEntryOneShot = LoaderEntrySelected（第二级 preset_oneshot 的同一规则：外层支持 ENTRY_ONESHOT、
 * LoaderEntrySelected 是纯 ASCII）。写不进去照常往下走；返回是否写入 */
static bool preset_oneshot(void)
{
    static char sel[96];
    uint64_t f = 0;
    if (!gk3_bli_features(&f) || !(f & GK3_BLI_FEAT_ENTRY_ONESHOT))
        return false;
    if (EFI_ERROR(gk3_bli_get(u"LoaderEntrySelected", sel, sizeof(sel))) || !sel[0])
        return false;
    for (const char *c = sel; *c; c++)
        if (*c == '?')
            return false;
    return !EFI_ERROR(gk3_bli_set(u"LoaderEntryOneShot", sel));
}

/* ------------------------------------------------------------------ 终止路径 */

static void __attribute__((noreturn)) terminal(void)
{
    uint64_t f = 0;
    gk3_screenf("gk3boot: no usable gk3boot second stage in boot_a or boot_b\n");
    if (self_why[0])
        gk3_screenf("  first stage %s: %s\n", GK3BOOT_VERSION, self_why);
    for (unsigned i = 0; i < n_tried; i++)
        gk3_screenf("  _%c: %s\n", 'a' + S->tried[i].slot, S->tried[i].why);
    if (bc_dirty && !write_bcab())
        gk3_screenf("  (the changes to BCAB could not be written)\n");
    /* 外层支持 LoaderConfigTimeoutOneShot 时让它显示菜单、不倒计时；写不进去就不复位（否则外层又启动我们，循环） */
    if (gk3_bli_features(&f) && (f & GK3_BLI_FEAT_CONFIG_TIMEOUT_ONE_SHOT) &&
        !EFI_ERROR(gk3_bli_set(u"LoaderConfigTimeoutOneShot", "menu-force"))) {
        gk3_screenf("Restarting into the boot menu in 10 s\n");
        gk3_bs->Stall(10 * 1000 * 1000);
        gk3_rt->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);
    } else {
        gk3_bs->SetWatchdogTimer(0, 0, 0, NULL);
        gk3_screenf("Powering off in 60 s\n");
        gk3_bs->Stall(60 * 1000 * 1000);
        gk3_rt->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, NULL);
    }
    for (;;)
        gk3_bs->Stall(1000 * 1000);
}

/* ------------------------------------------------------------------ 加载第二级 */

/* 加载并启动 slot 的第二级。只有失败才回来：这一份第二级 LoadImage 失败或返回时返回 GK3_BOOTC_S2_LOAD /
 * GK3_BOOTC_S2_RETURNED，原因记进 tried；与这一槽无关的失败（条目的 options 太长、做不出设备路径、LoadedImage）返回 0，
 * 原因在 self_why —— 换哪一槽都一样，不能因此把槽标为不可启动 */
static uint8_t start_s2(unsigned slot, const uint8_t *img, size_t len, const char *ver)
{
    static CHAR16 path[] = u"\\EFI\\gk3boot\\boot_a";
    EFI_HANDLE h = NULL;
    EFI_LOADED_IMAGE_PROTOCOL *li = NULL;
    long n = gk3_s1_loadopts(self_li->LoadOptions, self_li->LoadOptionsSize / sizeof(CHAR16), &info,
                             (uint16_t *)S->opts16, OPTS_MAX);
    if (n < 0) {
        gk3_snprintf(self_why, sizeof(self_why), "entry options too long (%u chars)",
                     (unsigned)(self_li->LoadOptionsSize / sizeof(CHAR16)));
        return 0;
    }
    path[sizeof(path) / sizeof(path[0]) - 2] = (CHAR16)('a' + slot);
    EFI_DEVICE_PATH_PROTOCOL *dp = gk3_file_dp(self_li->DeviceHandle, path);
    if (!dp) {
        gk3_snprintf(self_why, sizeof(self_why), "no device path for the second stage");
        return 0;
    }
    EFI_STATUS st = gk3_bs->LoadImage(FALSE, gk3_image, dp, (void *)img, len, &h);
    gk3_free(dp);
    if (EFI_ERROR(st)) {
        note(slot, "second stage %s: LoadImage: %s", ver, gk3_efi_strerror(st));
        return GK3_BOOTC_S2_LOAD;
    }
    st = gk3_bs->HandleProtocol(h, (EFI_GUID *)&gk3_guid_loaded_image, (void **)&li);
    if (EFI_ERROR(st) || !li) {
        gk3_bs->UnloadImage(h);
        gk3_snprintf(self_why, sizeof(self_why), "LoadedImage of the second stage: %s", gk3_efi_strerror(st));
        return 0;
    }
    li->LoadOptions = S->opts16;
    li->LoadOptionsSize = (UINT32)((n + 1) * sizeof(CHAR16));
    /* 第二级早期卡死时由固件复位（第二级开头自己再设一次） */
    gk3_bs->SetWatchdogTimer(WATCHDOG_SEC, WATCHDOG_CODE, 0, NULL);
    st = gk3_bs->StartImage(h, NULL, NULL);
    note(slot, "second stage %s returned %s", ver, gk3_efi_strerror(st));
    return GK3_BOOTC_S2_RETURNED;
}

/* ------------------------------------------------------------------ main */

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    const uint8_t *m = NULL;
    char ver[GK3_S2_VER_MAX + 1];
    void *mp = NULL;
    size_t ml = 0;
    gk3_bcb_info bi;
    gk3_vab v;
    unsigned hint = 0;
    bool rec_ok, attempt;

    gk3efi_init(image, st);
    if (!(S = gk3_alloc(sizeof(*S)))) {
        gk3_snprintf(self_why, sizeof(self_why), "out of memory (%u bytes)", (unsigned)sizeof(*S));
        terminal();
    }
    EFI_STATUS s = gk3_bs->HandleProtocol(image, (EFI_GUID *)&gk3_guid_loaded_image, (void **)&self_li);
    if (EFI_ERROR(s) || !self_li) {
        gk3_snprintf(self_why, sizeof(self_why), "LoadedImage: %s", gk3_efi_strerror(s));
        terminal();
    }
    parse_opts();
    gk3_memcpy(info.s1ver, GK3BOOT_VERSION, gk3_strlen(GK3BOOT_VERSION) + 1);

    const char *why = gk3_disk_open(&disk, self_li->DeviceHandle, true);
    if (!why)
        why = gk3_disk_check_esp(&disk);
    if (!why)
        why = gk3_disk_part_open(&disk, "misc", &misc);
    if (!why && misc.blocks * disk.dev.block_size < GK3_MISC_READ_SIZE)
        why = "misc is smaller than 64 KiB";
    if (!why && !(m = read_span(&misc, 0, GK3_MISC_READ_SIZE, &mp, &ml)))    /* 一直留着：写不进去时要换回 */
        why = "read misc";
    if (why) {
        gk3_snprintf(self_why, sizeof(self_why), "%s", why);
        terminal();
    }

    gk3_bcb_classify(m, &bi);
    gk3_vab_parse(m + GK3_MISC_SYSTEM_OFF, &v);
    uint8_t merge = v.valid ? v.merge_status : GK3_MERGE_UNKNOWN;
    rec_ok = gk3_rec_validate(m + GK3_MISC_GK3_OFF) == GK3_OK;
    if (opt.hint >= 0)
        hint = (unsigned)opt.hint;
    else if (rec_ok && gk3_rec_last_slot(m + GK3_MISC_GK3_OFF))
        hint = gk3_rec_last_slot(m + GK3_MISC_GK3_OFF) - 1u;
    gk3_memcpy(bc, m + GK3_MISC_BCAB_OFF, 32);
    attempt = bi.kind == GK3_BCB_NONE && !opt.dedicated && opt.force_slot < 0 && !opt.observe;

    for (unsigned round = 0; round < TRIES_MAX; round++) {
        const uint8_t *img = NULL;
        size_t len = 0;
        void *pages = NULL;
        size_t pl = 0;
        unsigned slot, src;
        const char *e;
        gk3_sel sel;

        info.tried = false;
        if (opt.force_slot >= 0) {
            /* 强制槽（测试用）：只试这一槽，不扣、不标 */
            slot = (unsigned)opt.force_slot;
            info.sel = GK3_S1SEL_FORCED;
            src = slot;
            if ((e = load_s2(slot, &img, &len, &pages, &pl, ver)) != NULL) {
                note(slot, "%s (forced by gk3.slot)", e);
                terminal();
            }
        } else {
            gk3_s1_select(bc, hint, merge, false, &sel);
            slot = sel.slot;
            if (sel.kind == GK3_SEL_BOOT) {
                info.sel = GK3_S1SEL_BOOT;
                src = slot;
                if ((e = load_s2(slot, &img, &len, &pages, &pl, ver)) != NULL) {
                    note(slot, "%s: marked unbootable", e);
                    bad_slot(slot, GK3_BOOTC_NO_S2);
                    continue;
                }
            } else {
                /* BCAB 无效（不能写）、两槽都不可启动、合并中：不扣、不标；第二级从哪一槽来都行，先选出的那一槽 */
                info.sel = sel.kind == GK3_SEL_BCAB_INVALID ? GK3_S1SEL_BCAB_INVALID
                         : sel.kind == GK3_SEL_NOSLOT       ? GK3_S1SEL_NOSLOT
                                                            : GK3_S1SEL_MERGING;
                if (sel.kind == GK3_SEL_BCAB_INVALID)
                    slot = hint;
                src = slot;
                if ((e = load_s2(slot, &img, &len, &pages, &pl, ver)) != NULL) {
                    note(slot, "%s", e);
                    if ((e = load_s2(slot ^ 1, &img, &len, &pages, &pl, ver)) != NULL) {
                        note(slot ^ 1, "%s", e);
                        terminal();
                    }
                    /* 第二级来自另一槽。BCAB 无效时就启动这一槽；noslot / merging 的槽号照旧（执行端自己找能用的
                     * 内核） */
                    src = slot ^ 1;
                    if (sel.kind == GK3_SEL_BCAB_INVALID)
                        slot = src;
                }
            }
            /* 扣 tries：只为选出的、未标成功的槽，只在 BCB 为空的正常开机 */
            if (sel.kind == GK3_SEL_BOOT && attempt && gk3_bcab_mark_attempt(bc, slot, NULL, NULL)) {
                bc_dirty = true;
                info.tried = true;
            }
        }
        info.slot = slot;
        if (bc_dirty && !write_bcab()) {
            /* 写不进去：不算扣过（第二级会再试着写，写不进去时 fail-open）；标不可启动的那几笔第二级照样会记事件 */
            info.tried = false;
            gk3_memcpy(bc, m + GK3_MISC_BCAB_OFF, 32);
            bc_dirty = false;
        }
        bool oneshot = info.tried && preset_oneshot();
        uint8_t fail = start_s2(src, img, len, ver);
        gk3_free_pages(pages, pl);
        /* 为这一槽预置的 OneShot 撤销：之后选出的槽要是不扣 tries，第二级不知道有它，留着会让下一次开机绕过外层的
         * 默认项（之后再扣 tries 时重新预置） */
        if (oneshot)
            (void)gk3_bli_set(u"LoaderEntryOneShot", NULL);
        if (!fail) {
            /* 与这一槽无关的失败：不标；为它扣的那一次还回去，终止路径写回 */
            if (info.tried && gk3_bcab_refund_attempt(bc, slot, NULL, NULL))
                bc_dirty = true;
            terminal();
        }
        if (info.sel != GK3_S1SEL_BOOT)
            terminal();
        bad_slot(slot, fail);
    }
    terminal();
    return EFI_SUCCESS;                /* 不可达 */
}
