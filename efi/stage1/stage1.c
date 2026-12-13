/*
 * gk3boot 第一级：ESP 上的固定路径 \EFI\gk3boot\gk3boot.efi，外层（Visor 或 systemd-boot）经条目
 * loader/entries/gk3-android.conf 启动它。它只做三件事：选出一个第二级版本目录 \EFI\gk3boot\<版本>\、
 * 维护试启动次数、用 LoadImage / StartImage 把控制交给那里的 gk3boot.efi（第二级）。
 *
 * 选法（规则在 libgk3core 的 core/src/s2.c，主机单测）：
 *   1. 读 GK3 记录（misc 偏移 8 KiB）里的第二级版本块；ESP 上有登记文件 \EFI\gk3boot\trial（OTA 的 postinstall 写）
 *      而记录还没采纳过它时，把它采纳为"试启动"并写回记录；
 *   2. 试启动中：每次加载之前先扣一次次数并写回（写不进去就这次不试）；目录缺失、次数用完、加载失败、第二级返回
 *      都把它标成失败（记录里保留失败的版本，之后的开机不再选它），改加载当前版本；
 *   3. 记录里没有可用的版本，或记录里的候选（试启动版本、当前版本）都加载失败或返回时，依次用指针文件
 *      \EFI\gk3boot\current 里的版本、目录扫描（版本串降序，跳过进行中与失败的试启动版本、没被采纳的登记里的
 *      版本；记录写不回去时按读到的那份记录判断）；
 *   4. 全都不行：终止路径 —— 屏幕上列出原因，外层支持 LoaderConfigTimeoutOneShot 时写 menu-force 后冷复位
 *      （外层显示菜单、不倒计时），否则 60 秒后关机。两种结局本身都不复位进入循环，但第一级不停止 EC 的开机看门狗，
 *      没人操作时约 60 秒后平板仍会关机再开机（README §4.4）。
 *
 * 交给第二级的 LoadOptions = 外层的 LoadOptions 去掉 gk3.s1= gk3.s1abi= gk3.ver= gk3.trial= gk3.s1why= 开头的词，
 * 再加 "gk3.s1=<第一级版本> gk3.s1abi=1 gk3.ver=<版本目录> gk3.trial=<0|1>"，不是按记录直接加载时另加
 * "gk3.s1why=<原因>"（gk3_s1_loadopts）。这是冻结的接口：以后的第一级必须能加载旧第二级，旧第一级也必须能加载新第二级。
 *
 * 禁止：不显示菜单、不画图、不读按键；ConOut 只在终止路径输出 ASCII 文字；不写 ESP；写入只限 GK3 记录的版本块
 * （采纳登记、扣减次数、标失败）与终止路径里的 LoaderConfigTimeoutOneShot；不碰 BCB、BCAB 与其他变量；
 * 任何情况下都不返回外层。正常开机的 I/O：GPT 与 2 KiB 记录各读一次、登记文件 Open 一次（不存在）、加载第二级。
 */
#include "gk3efi.h"

#include "gk3bli.h"
#include "gk3disk.h"

#ifndef GK3BOOT_VERSION
#define GK3BOOT_VERSION "dev"
#endif
#ifndef GK3S1_ABI
#define GK3S1_ABI 1
#endif
_Static_assert(GK3S1_ABI == GK3_S1_ABI, "GK3S1_ABI 与 libgk3core 的 gk3_s1_loadopts 不一致");

#define WATCHDOG_SEC 120
#define WATCHDOG_CODE 0x10003          /* 第二级用 0x10002；0x0000–0xFFFF 留给固件 */
#define TRIED_MAX 24
#define SCAN_MAX 16
#define OPTS_MAX 1024                  /* 交给第二级的 LoadOptions（UCS-2 字符，含 NUL）；第二级按 1024 字节读 */

/* postinstall 据此确认这个文件是第一级：二进制里的 ASCII 标记 "gk3boot-stage1 <版本>" */
__attribute__((used)) static const char kMarker[] = "gk3boot-stage1 " GK3BOOT_VERSION;

static EFI_LOADED_IMAGE_PROTOCOL *self_li;
static gk3_disk disk;
static gk3_part misc;
static bool disk_ok;                   /* 找到唯一整盘、misc 唯一，且记录所在的 2 KiB 读成功 */
static bool rec_valid;                 /* S->rec 有效（原本有效，或采纳登记时重建过）：目录扫描的排除规则用 */
static gk3_s2req req;
static bool have_req;
static gk3_s1plan plan;
static unsigned n_tried;
static char self_why[80];              /* 第一级自己出的问题（LoadedImage、分配内存） */

static const char *const kKind[] = {"?", "trial", "current", "pointer", "scan"};

/* 大块的状态放堆上（efi_main 开头 AllocatePool 一次）：gnu-efi 的链接脚本把 .bss 并进 .data、按零写进 PE，
 * 而第一级的 PE 有 64 KiB 的上限 */
static struct s1 {
    uint8_t rec[GK3_REC_SIZE], back[GK3_REC_SIZE];
    uint8_t read[GK3_REC_SIZE];        /* 读到的记录（gk3_s1_decide 改动之前）：写回失败时换回 rec，盘上仍是这一份 */
    CHAR16 opts16[OPTS_MAX];
    struct {                           /* 试过的候选与失败原因（终止路径逐行列出；同名只试一次） */
        char ver[64];
        uint8_t kind;
        char why[80];
    } tried[TRIED_MAX];
    char scan[SCAN_MAX][64];           /* 目录扫描：版本最高的 SCAN_MAX 个，降序 */
    unsigned n_scan;
} *S;

/* ------------------------------------------------------------------ 路径与文件 */

/* "\EFI\gk3boot\" + ver + "\" + file（ver 已合 gk3_s2_ver_ok）；ver 为 NULL 时是 "\EFI\gk3boot\" + file */
static bool path16(const char *ver, const char *file, CHAR16 *out, size_t cap)
{
    static const char root[] = "\\EFI\\gk3boot\\";
    size_t o = 0;
    for (const char *s = root; *s; s++)
        out[o++] = (CHAR16)*s;
    if (ver) {
        for (const char *s = ver; *s; s++) {
            if (o + 2 >= cap)
                return false;
            out[o++] = (CHAR16)*s;
        }
        out[o++] = u'\\';
    }
    for (const char *s = file; *s; s++) {
        if (o + 1 >= cap)
            return false;
        out[o++] = (CHAR16)*s;
    }
    out[o] = 0;
    return true;
}

/* 版本目录里有没有非空的 gk3boot.efi（只 Open + GetInfo，不读内容） */
static bool dir_ok(void *ctx, const char *ver)
{
    CHAR16 p[96];
    (void)ctx;
    return self_li && path16(ver, "gk3boot.efi", p, 96) && !EFI_ERROR(gk3_file_exists(self_li->DeviceHandle, p));
}

/* 读 ESP 上的小文件（不超过 cap 字节）进 out，*len 是长度。不存在、为空、过大或读不出都返回 false。 */
static bool read_small(const char *file, uint8_t *out, size_t cap, size_t *len)
{
    CHAR16 p[48];
    void *buf = NULL;
    size_t n = 0;
    if (!self_li || !path16(NULL, file, p, 48) || EFI_ERROR(gk3_file_read(self_li->DeviceHandle, p, &buf, &n, cap)))
        return false;
    gk3_memcpy(out, buf, n);
    gk3_free_pages(buf, n);
    *len = n;
    return true;
}

/* ------------------------------------------------------------------ 记录 */

static void read_record(bool *rec_ok, bool *rec_wr)
{
    const char *why = gk3_disk_open(&disk, self_li->DeviceHandle, true);
    if (!why)
        why = gk3_disk_check_esp(&disk);
    if (!why)
        why = gk3_disk_part_open(&disk, "misc", &misc);
    if (!why && gk3_part_read(&disk, &misc, GK3_MISC_GK3_OFF, S->rec, GK3_REC_SIZE))
        why = "read misc";
    disk_ok = !why;
    gk3_err v = disk_ok ? gk3_rec_validate(S->rec) : GK3_EIO;
    *rec_ok = disk_ok && v == GK3_OK;
    /* magic 对、版本号不同的记录来自以后的格式：不重建、不写入、不读其中的版本块（与读不到 misc 同样处理） */
    *rec_wr = disk_ok && v != GK3_EVERSION;
}

/* 封签、写 misc+8 KiB、逐块读回、再按字节比对 */
static bool write_record(void)
{
    gk3_rec_seal(S->rec);
    return gk3_part_write(&disk, &misc, GK3_MISC_GK3_OFF, S->rec, GK3_REC_SIZE, S->back) == GK3_OK;
}

/* ------------------------------------------------------------------ 加载第二级 */

static void fail(unsigned i, bool returned, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void fail(unsigned i, bool returned, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    gk3_vsnprintf(S->tried[i].why, sizeof(S->tried[i].why), fmt, ap);
    va_end(ap);
    switch (S->tried[i].kind) {
    case GK3_S1C_TRIAL:
        plan.why |= returned ? GK3_S1W_TRIAL_RETURNED : GK3_S1W_TRIAL_LOAD;
        /* 试启动版本自己失败了：标失败（之后不再选它），写回；写不进去就算了 */
        if (disk_ok && gk3_s1_trial_failed(S->rec, returned ? GK3_S2F_RETURNED : GK3_S2F_LOAD))
            write_record();
        break;
    case GK3_S1C_CUR:
        plan.why |= returned ? GK3_S1W_CUR_RETURNED : GK3_S1W_CUR_LOAD;
        break;
    default:                           /* 指针与扫描候选失败不另记 */
        break;
    }
}

static void try_ver(const char *ver, uint8_t kind)
{
    CHAR16 p[96];
    EFI_HANDLE h = NULL;
    EFI_LOADED_IMAGE_PROTOCOL *li = NULL;
    unsigned i;

    for (i = 0; i < n_tried; i++)
        if (gk3_s2_ver_eq(S->tried[i].ver, ver))
            return;                    /* 同名只试一次 */
    if (n_tried >= TRIED_MAX)
        return;
    i = n_tried++;
    gk3_memcpy(S->tried[i].ver, ver, gk3_strnlen(ver, GK3_S2_VER_MAX));
    S->tried[i].kind = kind;
    if (kind == GK3_S1C_POINTER)
        plan.why |= GK3_S1W_POINTER;
    else if (kind == GK3_S1C_SCAN)
        plan.why |= GK3_S1W_SCAN;

    EFI_DEVICE_PATH_PROTOCOL *dp = path16(ver, "gk3boot.efi", p, 96) ? gk3_file_dp(self_li->DeviceHandle, p) : NULL;
    if (!dp) {
        fail(i, false, "no device path for the file");
        return;
    }
    EFI_STATUS st = gk3_bs->LoadImage(FALSE, gk3_image, dp, NULL, 0, &h);
    gk3_free(dp);
    if (EFI_ERROR(st)) {
        fail(i, false, "LoadImage: %s", gk3_efi_strerror(st));
        return;
    }
    st = gk3_bs->HandleProtocol(h, (EFI_GUID *)&gk3_guid_loaded_image, (void **)&li);
    if (EFI_ERROR(st) || !li) {
        gk3_bs->UnloadImage(h);
        fail(i, false, "LoadedImage: %s", gk3_efi_strerror(st));
        return;
    }
    /* 试启动版本是按记录直接加载的：不带 gk3.s1why（此时最多只有 no_cur） */
    long n = gk3_s1_loadopts(self_li->LoadOptions, self_li->LoadOptionsSize / sizeof(CHAR16), GK3BOOT_VERSION, ver,
                             kind == GK3_S1C_TRIAL, kind == GK3_S1C_TRIAL ? 0 : plan.why, (uint16_t *)S->opts16,
                             OPTS_MAX);
    if (n < 0) {
        gk3_bs->UnloadImage(h);
        fail(i, false, "LoadOptions do not fit");
        return;
    }
    li->LoadOptions = S->opts16;
    li->LoadOptionsSize = (UINT32)((n + 1) * sizeof(CHAR16));
    /* 第二级早期卡死时由固件复位（第二级开头自己再设一次） */
    gk3_bs->SetWatchdogTimer(WATCHDOG_SEC, WATCHDOG_CODE, 0, NULL);
    st = gk3_bs->StartImage(h, NULL, NULL);
    fail(i, true, "returned %s", gk3_efi_strerror(st));
}

/* ------------------------------------------------------------------ 指针文件与目录扫描 */

static void try_pointer(void)
{
    uint8_t b[GK3_S2_VER_MAX + 1];
    char v[GK3_S2_VER_MAX + 1];
    size_t n = 0;
    /* 一行版本串加 LF（不超过 64 字节）；最后的 LF 可以没有 */
    if (!read_small("current", b, sizeof(b), &n))
        return;
    if (n && b[n - 1] == '\n')
        n--;
    if (n == 0 || n > GK3_S2_VER_MAX)
        return;
    gk3_memcpy(v, b, n);
    v[n] = 0;
    if (gk3_s2_ver_ok(v))
        try_ver(v, GK3_S1C_POINTER);
}

static bool scan_cb(const char *name, bool is_dir, void *ctx)
{
    unsigned k;
    (void)ctx;
    if (!is_dir || !gk3_s2_ver_ok(name))
        return true;
    /* 只留版本最高的 SCAN_MAX 个，按降序插入 */
    for (k = S->n_scan; k > 0 && gk3_s2_ver_cmp(S->scan[k - 1], name) < 0; k--)
        if (k < SCAN_MAX)
            gk3_memcpy(S->scan[k], S->scan[k - 1], 64);
    if (k >= SCAN_MAX)
        return true;
    gk3_memset(S->scan[k], 0, 64);
    gk3_memcpy(S->scan[k], name, gk3_strnlen(name, GK3_S2_VER_MAX));
    if (S->n_scan < SCAN_MAX)
        S->n_scan++;
    return true;
}

static void try_scan(void)
{
    gk3_dir_each(self_li->DeviceHandle, u"\\EFI\\gk3boot", scan_cb, NULL);
    for (unsigned k = 0; k < S->n_scan; k++) {
        const char *v = S->scan[k];
        /* 没扣次数的试启动版本、失败的版本、没被采纳的登记里的版本都不经扫描加载 */
        if (gk3_s1_scan_skip(S->rec, rec_valid, have_req ? &req : NULL, v) || !dir_ok(NULL, v))
            continue;
        try_ver(v, GK3_S1C_SCAN);
    }
}

/* ------------------------------------------------------------------ 终止路径 */

static void __attribute__((noreturn)) terminal(void)
{
    uint64_t f = 0;
    gk3_screenf("gk3boot: no usable boot program under \\EFI\\gk3boot\\\n");
    if (self_why[0])
        gk3_screenf("  first stage: %s\n", self_why);
    for (unsigned i = 0; i < n_tried; i++)
        gk3_screenf("  %s (%s): %s\n", S->tried[i].ver, kKind[S->tried[i].kind < 5 ? S->tried[i].kind : 0],
                    S->tried[i].why);
    /* 一个版本都没试过：说明是没有可用的版本目录（没有，或都按记录与登记排除了），而不是加载失败。第一级不写 ESP 日志，
     * 以后也只由安装器更新，屏幕上这一行是唯一的诊断 */
    if (!self_why[0] && !n_tried) {
        char w[160];
        if (gk3_s1why_format(plan.why, w, sizeof(w)) < 0)
            w[0] = 0;
        gk3_screenf("  nothing to try: %u version directories found, none usable; GK3 record %s%s%s\n", S->n_scan,
                    !disk_ok ? "unreadable" : rec_valid ? "valid" : "invalid", w[0] ? "; " : "", w);
    }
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

/* ------------------------------------------------------------------ main */

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    bool rec_ok = false, rec_wr = false;
    uint8_t tb[GK3_S2REQ_MAX];
    size_t tn = 0;

    gk3efi_init(image, st);
    if (!(S = gk3_alloc(sizeof(*S)))) {
        gk3_snprintf(self_why, sizeof(self_why), "out of memory (%u bytes)", (unsigned)sizeof(*S));
        terminal();
    }
    EFI_STATUS s = gk3_bs->HandleProtocol(image, (EFI_GUID *)&gk3_guid_loaded_image, (void **)&self_li);
    if (EFI_ERROR(s) || !self_li) {
        self_li = NULL;
        gk3_snprintf(self_why, sizeof(self_why), "LoadedImage: %s", gk3_efi_strerror(s));
        terminal();
    }
    read_record(&rec_ok, &rec_wr);
    gk3_memcpy(S->read, S->rec, GK3_REC_SIZE);
    have_req = read_small("trial", tb, sizeof(tb), &tn) && gk3_s2req_parse(tb, tn, &req) == GK3_OK;
    gk3_s1_decide(S->rec, rec_ok, rec_wr, have_req ? &req : NULL, dir_ok, NULL, &plan);
    rec_valid = rec_ok;
    if (plan.rec_write) {
        if (write_record()) {
            rec_valid = gk3_rec_validate(S->rec) == GK3_OK;
        } else {
            /* 写回失败：内存里改过的这份没写进去，不能再用来排除扫描的版本 —— 采纳登记时它的 trial_ver 已被登记的
             * 版本覆盖，盘上失败或进行中的版本就会经扫描加载。换回读到的记录：那个版本按记录跳过，登记里的版本按
             * "没被采纳"跳过（读到的 req_id 不等于登记的 id，或记录无效），两样都不会经扫描加载 */
            gk3_memcpy(S->rec, S->read, GK3_REC_SIZE);
            gk3_s1_plan_nowrite(&plan);   /* 这次不试启动：没有扣到次数就不能试 */
        }
    }
    for (unsigned k = 0; k < plan.n; k++)
        try_ver(plan.c[k].ver, plan.c[k].kind);
    try_pointer();
    try_scan();
    terminal();
    return EFI_SUCCESS;                /* 不可达 */
}
