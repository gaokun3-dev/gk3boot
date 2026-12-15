/*
 * gk3boot.efi —— 第二级（README.md）：随 ROM 放在 boot_a / boot_b 镜像（v2 头）的 second 段里，跟内核一起走 A/B。
 * 第一级（efi/stage1/stage1.c，ESP 上的固定路径 \EFI\gk3boot\gk3boot.efi）选槽、为未确认的槽扣 tries，从这一槽的
 * second 段加载本程序，把选槽结果交过来（LoadOptions 的 gk3.s1* 键）。本程序只启动 Android。
 *
 *   外层（Visor 或 systemd-boot）→ 条目 gk3-android.conf → 第一级 → 本程序 → 定位本盘 → 读 misc →（经第一级时用它的
 *   选槽结果，否则自己选槽）→（动作模式：必要时扣 tries、写 GK3 记录，写后读回）→ 读 boot_<x> 整份、校验 SHA1(id)
 *   → 拼 cmdline → 交接给内核（handoff.c）。
 *
 * 两种模式：
 *   观察模式 gk3.observe=1：决策照算，"会怎么做"只记日志；不写 misc、不扣 tries、不消费 BCB（块设备包装连 write 回调都不给）；
 *     每次开机写一份 ESP 日志。
 *   动作模式（gk3.observe=0 或不带 observe）：
 *     - 选中的槽未成功 → tries−1、重算 CRC、写回 misc+0x800、读回核对（gk3_blk_write_bytes_verify）；写不进去 → fail-open；
 *       tries 用完（tries 0 且未成功 = SetSlotAsUnbootable 的状态）下次自然落到另一槽 = 自动回滚（event=fallback）。
 *       经第一级时它已为正常开机扣过（gk3.s1tried=1），本程序不再扣；它没扣（BCB 不为空）而这一次仍启动 Android 时本程序扣；
 *     - GK3 记录（misc+8 KiB）：boot_streak +1（开机完成由 Android 侧的 HAL 清零），回落 / 看到 BCB 记事件；
 *       写回前清掉停用的字段（gk3_rec_clear_retired）；只改 last_slot（这次启动 Android 的槽，BCAB 无效时作提示槽）；
 *       本版不认识的字节原样带过；版本号不是 1 的记录（以后的格式）不重建、不写；写后读回，写不进去只记日志、照常启动
 *       （记录是参考信息）；
 *     - BCB 分派（缺省开，gk3.dispatch=0 关掉）：首跑迁移（没有迁移标记 ⇒ 清存量 BCB、只记录不执行）、
 *       按 gk3_dispatch_plan 去执行端 / 清掉 / 3 次上限；两槽都不可启动、合并中不许换槽、已确认的槽连续
 *       GK3_BOOTLOOP_THRESHOLD 次没开机完成 ⇒ 也去执行端（why=noslot / merging / bootloop）；
 *     - recovery放在boot里（BOARD_USES_RECOVERY_AS_BOOT，ramdisk里有first_stage_ramdisk/与system/bin/recovery，
 *       gk3_ramdisk_scan）：正常启动加androidboot.force_normal_boot=1；boot-recovery、--wipe_data、
 *       --prompt_and_wipe_data不加它启动同一份boot_x（= recovery），BCB留给recovery处理、清除，不扣tries、不加boot_streak；
 *       同一份BCB交给recovery GK3_RECOVERY_MAX_ENTRIES次仍未清除，下一次先清BCB、进执行端菜单（why=recovery_loop）。
 *       ramdisk是旧结构或认不出来时照旧：不加这个参数，recovery类请求进执行端；
 *     - 执行端：同一个 boot_x 里的 zboot 内核 + 嵌在本程序里的 fastboot.img 作 initrd（同一套交接，handoff.c），
 *       cmdline 由 gk3_cmdline_fastboot 拼。执行端缺失 / 读不出 / 内核读不出 ⇒ 记日志、照常启动 Android（不消费 BCB；
 *       recovery_loop例外：入口清掉BCB、记事件，免得每次开机都走到这里）；两槽都不可启动、合并中时执行端不可用，或用户
 *       自己选了执行端（启动菜单的刷机模式、gk3.action 专用条目）⇒ fail-open；
 *       进执行端那一次不扣 tries、不加 boot_streak；bootloader / fastboot / recovery 类 BCB 进之前清掉，wipe 类留给执行端；
 *     - ESP 日志只在异常时写（正常路径对 ESP 零写入），屏幕上也不打字。
 *
 * 第一级交来的 LoadOptions 键（第一级 ABI 2，README §4.3，gk3_s1_parse）：gk3.s1=<第一级版本> gk3.s1abi=2
 * gk3.s1slot=a|b gk3.s1sel=boot|bcab_invalid|noslot|merging|forced gk3.s1tried=0|1 [gk3.s1bad=<槽><原因>,…]。
 * 没有 gk3.s1 = 不经第一级（QEMU、开发时直接启动本程序）：自己选槽、扣 tries；键不合规时记异常日志，同样按不经第一级
 * 处理，不 fail-open。经第一级时传给 Android androidboot.gk3boot.s1；gk3.s1bad 的每一项在 GK3 记录里补记事件
 * boot_corrupt（第一级不写记录），不启动 Android 的出口也记（rec_s1bad）。
 *
 * 启动菜单（README §5.5，menu.c）：开机时按着电源键再按音量键（libgk3core 的 gk3_keys_menu 判定；电源键没按着时零等待），
 * 动作模式的正常入口在分派之前弹出：启动 Android、恢复模式、刷机模式、第三方 Recovery、其他系统、关机，只列当时走得通的项。
 * 除启动 Android 外都不扣 tries：第一级已为这一槽扣过时，选了别的项就把那一次还回去（s1_refund）。
 *
 * fail-open（README §5.6）：可恢复的处理（换槽、进执行端）都做过之后仍无法启动 Android（执行端不可用、boot_x 无法使用、交接
 * 返回、选项不合法、未找到盘等）→ 写 ESP 日志 → fail-open 菜单：上方是原因，下方是
 * 当时可用的项（"启动 Android" = 冷复位重试）。菜单连续 300 秒没有输入就关机；没有 GOP 时 60 秒后关机。除了用户选的项，
 * 不冷复位、不返回外层：返回或复位都会让外层再次启动我们，形成无人值守的重启循环。
 *
 * 预置 LoaderEntryOneShot（README §5.7）：交给 boot_x 里的 recovery、执行端、第三方 Recovery 之前，fail-open 菜单里
 * "启动 Android"冷复位之前，经第一级时发现 boot_x 内容损坏、标为不可启动后冷复位之前（README §5.3），以及动作模式下
 * 还在验证的开机（扣了 tries 的槽；第一级扣的由第一级写）一开始，把它写成外层这次开机写下的 LoaderEntrySelected，
 * 从那里重启或中途崩溃仍回到这个条目，不进外层的默认项；还在验证的开机由 HAL 在开机完成时删除。
 * 专用条目（带 gk3.action / gk3.initrd）不写：那个 ID 就是专用条目自己。预置之后在启动菜单或 fail-open 菜单里关机时
 * （含 300 秒无输入、没有 GOP），关机之前撤销（undo_oneshot）：否则下一次按电源键外层直接启动这个条目，而不是它的默认项。
 *
 * LoadOptions（条目的 options 行，空格分隔；第一级原样转交）：
 *   gk3.observe=0|1   1 = 观察模式；0 或不带 = 动作模式
 *   gk3.dispatch=0|1  BCB 分派开关（缺省 = 编译期 GK3BOOT_DISPATCH_DEFAULT，出厂 1；0 只用于调试）
 *   gk3.action=fastboot|menu  直接进执行端（why=fastboot|menu；不看分派开关、不碰 BCB）
 *   gk3.fbtcp=0|1     执行端打开 TCP 5554（开发用，不认证；原样传给执行端的 cmdline）
 *   gk3.slot=a|b      强制启动这一槽（测试用；决策照算照记；动作模式下不扣 tries）
 *   gk3.hint=a|b      BCAB 无效时按它启动；缺省取 GK3 记录里的 last_slot，再没有就是 a
 *   gk3.initrd=<ESP 路径>  第三方 recovery：用这一份 initrd、boot_x 的内核启动（不碰 BCB / tries）
 *   gk3.touchmap=<0-7>  启动菜单的触摸坐标映射（menu.h），缺省 0
 *   gk3.menudebug=0|1   启动菜单底部显示触摸原始坐标（校准 touchmap 用）
 *   gk3.menupick=<项>   本次运行第一次要显示的菜单（按键菜单或 fail-open 菜单）不画、当作选了这一项
 *                       （android|recovery|fastboot|fox|other|poweroff；给了就视为按键触发；QEMU 场景用，QEMU 里没有 PMIC）
 */
#include "gk3efi.h"

#include "gk3bli.h"
#include "gk3disk.h"
#include "gk3ecwdt.h"
#include "gk3keys.h"
#include "handoff.h"
#include "logo.h"
#include "menu.h"

#ifndef GK3BOOT_VERSION
#define GK3BOOT_VERSION "dev"
#endif
#ifndef GK3BOOT_DISPATCH_DEFAULT
#define GK3BOOT_DISPATCH_DEFAULT 1     /* 执行端与迁移早已同版发布；efi/Makefile 的 DISPATCH_DEFAULT 同值 */
#endif

/* 第一级据此认第二级（gk3_s2img_check）：标记里写明认得的第一级 ABI */
__attribute__((used)) static const char kS2Marker[] = GK3_S2_MARKER GK3BOOT_VERSION;
/* 执行端（efi/boot/fbimg_blob.S，构建时由 FASTBOOT_IMG 嵌入；没有嵌入时长度为 0） */
extern const uint8_t gk3_fbimg[], gk3_fbimg_end[];
#define FBIMG_LEN ((size_t)(gk3_fbimg_end - gk3_fbimg))

#define WATCHDOG_SEC 120               /* step_header 一开始就设：哪一步卡死，固件到时复位 */
#define WATCHDOG_CODE 0x10002          /* 0x0000–0xFFFF 留给固件 */
#define LOG_CAP (256u * 1024u)
#define LOG_MAX 1000u                  /* boot-0 … boot-999；满了只上屏幕（README 的上机步骤里有清理） */
#define BOOTIMG_MAX (128ull * 1024 * 1024)

static uint64_t T0;
static EFI_LOADED_IMAGE_PROTOCOL *self_li;
static gk3_logfile g_log;
static bool g_log_tried;               /* 已经试过建日志文件（成功与否） */

static struct {
    bool observe;              /* 观察模式 */
    bool dispatch;             /* BCB 分派开关 */
    int force_slot;            /* -1 = 不强制 */
    int hint;                  /* -1 = 没给 gk3.hint */
    char action[12];           /* gk3.action：fastboot / menu，空 = 不直接进执行端 */
    bool fbtcp;                /* gk3.fbtcp=1 */
    char initrd[96];           /* gk3.initrd：ESP 上的 initrd 路径（第三方 recovery），空 = 用 boot_x 自带的 */
    unsigned touchmap;         /* gk3.touchmap */
    bool menudebug;            /* gk3.menudebug=1 */
    int menupick;              /* gk3.menupick：-1 = 没给 */
} opt = {false, GK3BOOT_DISPATCH_DEFAULT, -1, -1, "", false, "", 0, false, -1};

/* 第一级交来的选槽结果（README §4.3）。via = 经第一级（ABI 2 的键齐全且合规）；i 只在 via 时有效 */
static struct {
    bool via;
    gk3_s1info i;
} s1;

static unsigned g_hint;                /* 生效的 hint（step_misc 定：gk3.hint > 记录里的 last_slot > a） */
static char g_serial[64];              /* SMBIOS的整机序列号（step_serial），最长63个字符，与gk3-fastbootd的G.serial相同；空 = 不传 */
static bool g_fox;                     /* gk3.initrd 给了：这一趟是启动 ESP 上的第三方 recovery（不碰 BCB / tries） */
static bool g_menu;                    /* 开机时按着电源键再按音量键（或给了 gk3.menupick）：动作模式里在分派之前弹启动菜单 */
static const char *g_dedicated;        /* 专用条目（"gk3.action" / "gk3.initrd"，条目自己带的）；NULL = 不是。不预置 OneShot */
static char g_oneshot[96];             /* 这次运行写过的 LoaderEntryOneShot（preset_oneshot）；空 = 没写过。关机之前撤销 */

#define MS() ((unsigned long long)(gk3_us_since(T0) / 1000u))
#define MSF(us) (unsigned long long)((us) / 1000u), (unsigned long long)((us) / 100u % 10u)

static void hex_str(const uint8_t *p, size_t n, char *out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 3 <= cap; i++)
        o += (size_t)gk3_snprintf(out + o, cap - o, "%02x", p[i]);
    if (cap)
        out[o < cap ? o : cap - 1] = 0;
}

static int str_cmp(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

/* ------------------------------------------------------------------ 日志 */

/* 日志文件按需建：观察模式一开始就建；动作模式只在第一次出异常（notable / anomaly / fail-open）时建 ——
 * 内存里的缓冲从头记着，建文件时整段写进去（gk3_lg.synced 从 0 开始），所以异常之前的经过也在文件里。 */
static void log_ensure(void)
{
    if (g_log.open)
        return;
    if (g_log_tried) {
        gk3_log_reopen(&g_log);        /* 交接失败回来时文件已关；从没建成过（path 空）就什么也不做 */
        return;
    }
    g_log_tried = true;
    if (!self_li)
        return;
    if (gk3_log_open_seq(&g_log, self_li->DeviceHandle, u"\\EFI\\gk3boot\\log", "boot-", LOG_MAX)) {
        gk3_logf("log_file: \\EFI\\gk3boot\\log\\boot-%u.txt\n", g_log.n);
        gk3_log_sync();
    } else {
        gk3_logf("!! no log file (screen only); continuing\n");
    }
}

/* 动作模式里"值得留一份 ESP 日志"的事：prefix "!!" = 出错（写失败等），"note:" = 不正常但按设计处理了
 * （回落、BCAB 无效、BCB 没消费、强制槽…）。观察模式下日志本来就开着，这里只是多记一行。 */
static void __attribute__((format(printf, 2, 3))) flag_log(const char *prefix, const char *fmt, ...)
{
    static char line[600];
    va_list ap;
    va_start(ap, fmt);
    gk3_vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    gk3_logf("%s %s\n", prefix, line);
    log_ensure();
    gk3_log_sync();
}
#define notable(...) flag_log("note:", __VA_ARGS__)
#define anomaly(...) flag_log("!!", __VA_ARGS__)

/* ------------------------------------------------------------------ fail-open */

static void pre_start(void)
{
    gk3_logd("gk3boot.result=handoff t=%llu ms (log closed before StartImage)\n", MS());
    gk3_log_close(&g_log);
}

static void __attribute__((noreturn)) failopen_menu(const char *why);    /* main 之前 */
static void preset_oneshot(const char *before);                          /* 交接一节 */
static void adopt_s1_oneshot(void);                                      /* 同上 */
static void rec_s1bad_failopen(void);                                    /* GK3 记录一节 */

/* Android 确实无法启动时（README §5.6；可恢复的处理 —— 换槽、进执行端 —— 都已做过）：记日志并写入 ESP；第一级拒绝的槽
 * 还没记进 GK3 记录时写一次（rec_s1bad_failopen）；然后显示 fail-open 菜单（上方是原因，下方是当时可用的项），
 * 由用户选择。
 * 不冷复位（除用户选择的项外）、不返回外层（返回或复位都会让外层再次启动我们，无人值守时形成重启循环），也不写
 * LoaderEntryOneShot 去别的条目。菜单里选的项再失败时回到这里、换成新的原因。 */
static void __attribute__((noreturn, format(printf, 2, 3))) fail_open(const char *stage, const char *fmt, ...)
{
    static char why[512];
    va_list ap;
    va_start(ap, fmt);
    gk3_vsnprintf(why, sizeof(why), fmt, ap);
    va_end(ap);

    gk3_lg.screen = true;              /* 动作模式平时不上屏幕；失败要让人看得见 */
    log_ensure();
    gk3_logf("\n!! FAIL-OPEN at %s: %s\n", stage, why);
    gk3_logf("gk3boot.result=fail-open stage=%s t=%llu ms\n", stage, MS());
    rec_s1bad_failopen();
    if (gk3_lg.file_failed)
        gk3_screenf("!! log file write failed: %s (log is incomplete)\n", gk3_efi_strerror(gk3_lg.file_err));
    gk3_log_sync();
    failopen_menu(why);
}

/* ------------------------------------------------------------------ 选项 */

/* 找 " key=" 形式的 token，值拷进 out（到空白为止）；没有返回 false */
static bool opt_get(const char *s, const char *key, char *out, size_t cap)
{
    size_t kl = gk3_strlen(key), sl = gk3_strlen(s);
    for (size_t i = 0; i + kl <= sl; i++) {
        if ((i == 0 || s[i - 1] == ' ') && !gk3_memcmp(s + i, key, kl)) {
            size_t n = 0;
            for (const char *q = s + i + kl; *q && *q != ' ' && n + 1 < cap; q++)
                out[n++] = *q;
            out[n] = 0;
            return true;
        }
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

/* 0/1 开关；不是 0/1 → -1 */
static int opt_bool(const char *v)
{
    return (v[0] == '0' || v[0] == '1') && !v[1] ? v[0] - '0' : -1;
}

/* 第一级交来的键（README §4.3，gk3_s1_parse）：齐全且合规才算经第一级。不合规时记异常日志、按不经第一级处理
 * （自己选槽、扣 tries），不 fail-open：第二级不能因为第一级交来的键而起不来。 */
static void parse_s1(const char *opts)
{
    static const char *const bcn[] = {"", "header", "id", "kernel", "ramdisk", "dtb", "no-gk3boot", "load", "returned"};
    gk3_err e = gk3_s1_parse(opts, &s1.i);
    if (e == GK3_ENOENT) {
        gk3_logf("s1: not loaded by the first stage (no gk3.s1)\n");
        return;
    }
    if (e) {
        anomaly("s1: the first stage's keys are not those of ABI %u (%s); selecting the slot here", GK3_S1_ABI,
                gk3_strerror(e));
        return;
    }
    s1.via = true;
    /* 第一级到这里的耗时：通用定时器从上电起计数，与开机时间线的其他读数对照 */
    uint64_t hz = gk3_tick_hz();
    gk3_logf("s1: first stage %s: slot _%c (%s), tries %s; second stage entered at %llu ms on the generic timer\n",
             s1.i.s1ver, 'a' + s1.i.slot, gk3_s1sel_name(s1.i.sel),
             s1.i.tried ? "decremented and written by the first stage" : "not decremented by the first stage",
             hz ? (unsigned long long)(T0 / (hz / 1000 ? hz / 1000 : 1)) : 0ull);
    for (unsigned k = 0; k < s1.i.n_bad; k++)
        notable("s1: the first stage refused boot_%c (%s, aux %u) and marked it unbootable", 'a' + s1.i.bad[k].slot,
                s1.i.bad[k].why < sizeof(bcn) / sizeof(bcn[0]) ? bcn[s1.i.bad[k].why] : "?", s1.i.bad[k].why);
}

static void step_header(void)
{
    static char opts[1024];
    char v[40];
    char ip[96];                   /* gk3.initrd 的值：ESP 路径，比 v[40] 长 */
    EFI_STATUS st;
    int b;

    gk3_logf("gk3boot %s  (observe + action modes)\n", GK3BOOT_VERSION);
    st = gk3_bs->SetWatchdogTimer(WATCHDOG_SEC, WATCHDOG_CODE, 0, NULL);
    gk3_logf("watchdog: %u s %s\n", WATCHDOG_SEC, EFI_ERROR(st) ? gk3_efi_strerror(st) : "armed");

    st = gk3_bs->HandleProtocol(gk3_image, (EFI_GUID *)&gk3_guid_loaded_image, (void **)&self_li);
    if (EFI_ERROR(st) || !self_li) {
        self_li = NULL;
        fail_open("self", "LoadedImage(self): %s", gk3_efi_strerror(st));
    }
    opts[0] = 0;
    if (self_li->LoadOptions && self_li->LoadOptionsSize >= 2)
        gk3_ucs2_to_ascii(self_li->LoadOptions, self_li->LoadOptionsSize / 2, opts, sizeof(opts));
    gk3_logf("load_options: \"%s\"\n", opts);
    /* 第一级交来的键先读、它预置的 OneShot 先接手（README §5.7）：下面任何一个选项不合法都会 fail-open，第一级对同一个
     * 不合法的值按没给处理、照常扣了 tries、预置了 OneShot；不先接手的话，在 fail-open 菜单里关机时撤销不了它 */
    parse_s1(opts);
    if (s1.via && s1.i.tried)
        adopt_s1_oneshot();

    if (opt_get(opts, "gk3.hint=", v, sizeof(v)) && (opt.hint = slot_letter(v)) < 0)
        fail_open("options", "gk3.hint=%s is not a|b", v);
    if (opt_get(opts, "gk3.observe=", v, sizeof(v))) {
        if ((b = opt_bool(v)) < 0)
            fail_open("options", "gk3.observe=%s is not 0|1", v);
        opt.observe = b;
    }
    if (opt_get(opts, "gk3.dispatch=", v, sizeof(v))) {
        if ((b = opt_bool(v)) < 0)
            fail_open("options", "gk3.dispatch=%s is not 0|1", v);
        opt.dispatch = b;
    }
    if (opt_get(opts, "gk3.slot=", v, sizeof(v)) && (opt.force_slot = slot_letter(v)) < 0)
        fail_open("options", "gk3.slot=%s is not a|b", v);
    if (opt_get(opts, "gk3.action=", v, sizeof(v))) {
        if (str_cmp(v, "fastboot") && str_cmp(v, "menu"))
            fail_open("options", "gk3.action=%s is not fastboot|menu", v);
        gk3_memcpy(opt.action, v, gk3_strlen(v) + 1);
        g_dedicated = "gk3.action";
    }
    if (opt_get(opts, "gk3.fbtcp=", v, sizeof(v))) {
        if ((b = opt_bool(v)) < 0)
            fail_open("options", "gk3.fbtcp=%s is not 0|1", v);
        opt.fbtcp = b;
    }
    if (opt_get(opts, "gk3.initrd=", ip, sizeof(ip))) {
        /* 这条选项的值是一个 ESP 路径，比别的选项长，不放 v[40]；放不下就判非法，
         * 不能静默截断成另一个路径。 */
        if (!ip[0])
            fail_open("options", "gk3.initrd= is empty");
        gk3_memcpy(opt.initrd, ip, gk3_strlen(ip) + 1);
        g_dedicated = "gk3.initrd";
    }
    if (opt_get(opts, "gk3.touchmap=", v, sizeof(v))) {
        if (v[0] < '0' || v[0] > '7' || v[1])
            fail_open("options", "gk3.touchmap=%s is not 0-7", v);
        opt.touchmap = (unsigned)(v[0] - '0');
    }
    if (opt_get(opts, "gk3.menudebug=", v, sizeof(v))) {
        if ((b = opt_bool(v)) < 0)
            fail_open("options", "gk3.menudebug=%s is not 0|1", v);
        opt.menudebug = b;
    }
    if (opt_get(opts, "gk3.menupick=", v, sizeof(v))) {
        for (int p = 0; p < GK3_PICK_COUNT && opt.menupick < 0; p++)
            if (!str_cmp(v, gk3_pick_name((gk3_pick)p)))
                opt.menupick = p;
        if (opt.menupick < 0)
            fail_open("options", "gk3.menupick=%s is not a menu item", v);
    }
    g_fox = opt.initrd[0] != 0;
    if (g_fox && opt.action[0])
        fail_open("options", "gk3.initrd= and gk3.action= together are ambiguous (a recovery initrd, or the executor?)");
    gk3_logf("mode: %s dispatch=%s force_slot=%c hint=%c\n", opt.observe ? "observe" : "action",
             opt.dispatch ? "on" : "off", opt.force_slot < 0 ? '-' : 'a' + opt.force_slot,
             opt.hint < 0 ? '-' : 'a' + opt.hint);
    if (opt.action[0] || opt.fbtcp)
        gk3_logf("executor options: action=%s fbtcp=%u\n", opt.action[0] ? opt.action : "-", opt.fbtcp);
    if (opt.observe) {
        /* 观察模式：上屏幕（把到这里为止的几行补打出来）、每次都留日志 */
        gk3_lg.screen = true;
        gk3_screenf("\n%s", gk3_lg.buf ? gk3_lg.buf : "");   /* 开头的换行：systemd-boot 可能把光标留在行中间 */
        log_ensure();
    } else {
        /* 动作模式：正常路径不上屏幕、不写 ESP；日志先只在内存里，出异常时才写进 ESP */
        if (opt.force_slot >= 0)
            notable("gk3.slot=%c forces the slot in action mode: no tries are written for it", 'a' + opt.force_slot);
    }
}

/* ------------------------------------------------------------------ 0'. 整机序列号
 *
 * 从SMBIOS取整机序列号，交接时传给Android与recovery（androidboot.serialno）和执行端（gk3.serialno），
 * 三处的adb/fastboot序列号因此相同。recovery不挂载vendor，读不到Android侧serialno.rc的结果，只能靠这里。
 * 取不到时不传：Android照旧由serialno.rc决定。 */
static void step_serial(void)
{
    const uint8_t *tbl;
    size_t len;
    unsigned type = 0;
    gk3_err e;
    if (!gk3_efi_smbios_table(&tbl, &len)) {
        gk3_logf("serialno: no SMBIOS table\n");
        return;
    }
    e = gk3_smbios_serial(tbl, len, g_serial, sizeof(g_serial), &type);
    if (e == GK3_ENOSPC)
        gk3_logf("serialno: SMBIOS serial longer than %u chars, not passed\n", (unsigned)sizeof(g_serial) - 1);
    else if (e)
        gk3_logf("serialno: none usable in SMBIOS (%s)\n", gk3_strerror(e));
    else
        gk3_logf("serialno: from SMBIOS type %u, %u chars\n", type, (unsigned)gk3_strlen(g_serial));
}

/* ------------------------------------------------------------------ 1. 本盘 + GPT（找盘规则在 efi/lib/gk3disk.c，第一级共用） */

static gk3_disk disk;                  /* esp_uuid：自己 ESP 的 PARTUUID（HD 节点），执行端 cmdline 的 gk3.esp */

static void step_disk(void)
{
    uint64_t t = gk3_ticks();
    /* 观察模式只读（write / flush 都是 NULL）；动作模式才给写回调，且只写 misc 的两处（step_misc） */
    const char *why = gk3_disk_open(&disk, self_li->DeviceHandle, !opt.observe);
    if (why)
        fail_open("disk", "%s", why);

    /* 入口硬要求的五个名字各恰好一个（同探针 unique_required；metadata 只记录） */
    static const char *const req[] = {"misc", "boot_a", "boot_b", "super", "userdata"};
    const char *bad = NULL;
    gk3_err e = gk3_gpt_require_unique(&disk.gpt, req, sizeof(req) / sizeof(req[0]), &bad);
    if (e)
        fail_open("disk", "GPT name %s: %s", bad ? bad : "?", gk3_strerror(e));
    gk3_gpt_part mp;
    gk3_logd("gpt: metadata %s\n", gk3_gpt_find(&disk.gpt, "metadata", &mp) ? "not unique/absent" : "unique");
    /* 自己的 ESP 在这张表里对得上吗（HD 节点的分区号与 PARTUUID）—— 对不上说明设备路径前缀骗了我们 */
    if ((why = gk3_disk_check_esp(&disk)) != NULL)
        fail_open("disk", "%s", why);
    char g[37];
    gk3_guid_str(disk.gpt.disk_guid, g);
    gk3_logf("disk: gpt %s, %u partitions, misc/boot_a/boot_b/super/userdata unique, esp=p%u  [%llu.%llu ms]\n", g,
             gk3_gpt_count(&disk.gpt), disk.esp_index, MSF(gk3_us_since(t)));
}

static void part(const char *name, gk3_gpt_part *p)
{
    gk3_err e = gk3_gpt_find(&disk.gpt, name, p);
    if (e)
        fail_open("disk", "%s: %s", name, gk3_strerror(e));
}

/* ------------------------------------------------------------------ 2. misc：解码、选槽；动作模式下扣 tries、写 GK3 记录、BCB 分派 */

static const char *const selk[] = {"boot", "bcab_invalid", "noslot", "merging"};

/* 分派打开、执行端也在时会怎么处理这份 BCB（观察模式与分派关时只记录） */
static const char *bcb_would(gk3_bcb_kind k)
{
    switch (k) {
    case GK3_BCB_NONE: return "normal boot";
    case GK3_BCB_BOOTLOADER: return "clear BCB, then executor why=bootloader";
    case GK3_BCB_FASTBOOT: return "clear BCB, then executor why=fastboot";
    case GK3_BCB_WIPE:
        return "boot_x's recovery if it has one (BCB left for it; 3-entry cap), else executor why=wipe (BCB cleared "
               "by executor after wiping; 3-entry cap)";
    case GK3_BCB_PROMPT_WIPE:
        return "boot_x's recovery if it has one (BCB left for it; 3-entry cap), else executor why=prompt_wipe "
               "(never auto-cleared)";
    case GK3_BCB_RECOVERY:
        return "boot_x's recovery if it has one (BCB left for it; 3-entry cap), else clear BCB, then executor "
               "recovery menu why=recovery";
    case GK3_BCB_UNKNOWN: return "record in GK3, clear, boot normally";
    }
    return "?";
}

static unsigned g_slot;
static const char *g_event = "none";
static char g_streak[4];               /* 动作模式写进 GK3 的 boot_streak（cmdline 用）；空 = 不报 */

static gk3_part misc;                  /* misc 分区；scratch 两块，gk3_blk_write_bytes_verify 用 */

/* 写 misc 分区内 [off, off+len)，写后逐块读回（gk3_blk_write_bytes_verify），再按字节读一遍与 data 比对 */
static gk3_err misc_write(uint32_t off, const uint8_t *data, size_t len, uint8_t *back)
{
    return gk3_part_write(&disk, &misc, off, data, len, back);
}

/* 整份 BCB 清零写回（= clear_bootloader_message） */
static gk3_err bcb_clear_write(void)
{
    static uint8_t z[GK3_MISC_BCB_SIZE], back[GK3_MISC_BCB_SIZE];
    gk3_memset(z, 0, sizeof(z));
    return misc_write(GK3_MISC_BCB_OFF, z, sizeof(z), back);
}

/* ------------------------------------------------------------------ 3. boot_<x>：整份读进来、校验、拆段 */

static struct {
    uint8_t *img;
    size_t img_len;
    gk3_bootimg b;
    uint8_t hdr[4096];
    unsigned slot;
    unsigned rd_known, rd_found; /* ramdisk里的GK3_RD_*：已知有没有的项 / 见到的项（boot_has） */
    bool read_err;             /* 最近一次 load_boot 失败是读取错误（否则是内容错误，README §5.3） */
    uint32_t bad;              /* 内容错误的原因码（GK3_BOOTC_*，事件 boot_corrupt 的 aux） */
} boot;

/* 读 boot_<slot> 整份、校验 SHA1(id)、内核是 PE、有 ramdisk、dtb 是 FDT。成功返回 NULL；失败返回原因（静态缓冲），
 * 已分配的镜像缓冲释放掉。Android 与执行端共用（执行端用同一个 boot_x 里的内核）。
 * 失败分两类（README §5.3），记在 boot.read_err / boot.bad：
 *   内容错误：头解析失败、头版本不是 2、total_size 不合理、SHA1(id) 不符、内核不是 PE、没有 ramdisk、FDT 无效 ——
 *             boot_x 里的数据本身已损坏，可以把这一槽标成不可启动、换另一槽；
 *   读取错误：GPT 里没有 boot_x、分配内存失败、读头或读整份时的 I/O 错误 —— 可能只是这一次的故障，不能据此写 BCAB。 */
static const char *load_boot(unsigned slot)
{
    static char why[300];
    gk3_gpt_part p;
    char name[8] = "boot_a", hx[48], want[48];
    name[5] = (char)('a' + slot);
    boot.rd_known = boot.rd_found = 0;
    boot.read_err = true;
    boot.bad = 0;
    if (boot.img) {
        gk3_free_pages(boot.img, boot.img_len);
        boot.img = NULL;
    }
    gk3_err e = gk3_gpt_find(&disk.gpt, name, &p);
    if (e) {
        gk3_snprintf(why, sizeof(why), "%s: %s", name, gk3_strerror(e));
        return why;
    }
    uint32_t bs = disk.dev.block_size;
    uint64_t pbytes = (p.last_lba - p.first_lba + 1) * bs;
    uint8_t *h = gk3_alloc_pages(4096);
    if (!h)
        return "alloc";
    if (disk.dev.read(disk.dev.ctx, p.first_lba, 4096 / bs, h)) {
        gk3_free_pages(h, 4096);
        gk3_snprintf(why, sizeof(why), "read %s header: %s", name, gk3_efi_strerror(disk.ctx.last_err));
        return why;
    }
    gk3_memcpy(boot.hdr, h, 4096);
    gk3_free_pages(h, 4096);
    /* 从这里起，除了分配内存与读整份镜像，失败都是内容错误 */
    boot.read_err = false;
    boot.bad = GK3_BOOTC_HEADER;
    e = gk3_bootimg_parse(boot.hdr, sizeof(boot.hdr), pbytes, &boot.b);
    if (e) {
        gk3_snprintf(why, sizeof(why), "%s header: %s (first bytes %02x %02x %02x %02x)", name, gk3_strerror(e),
                     boot.hdr[0], boot.hdr[1], boot.hdr[2], boot.hdr[3]);
        return why;
    }
    gk3_bootimg *b = &boot.b;
    if (b->version != 2) {
        gk3_snprintf(why, sizeof(why), "%s: header v%u, this build expects v2 (kernel+ramdisk+dtb in one image)",
                     name, b->version);
        return why;
    }
    if (b->total_size > BOOTIMG_MAX) {
        gk3_snprintf(why, sizeof(why), "%s: total %llu bytes is implausible", name, (unsigned long long)b->total_size);
        return why;
    }
    hex_str(b->id, 20, want, sizeof(want));
    gk3_logf("%s: p%u v%u page=%u kernel=%u ramdisk=%u dtb=%u total=%llu id=%s\n", name, p.index, b->version,
             b->page_size, b->kernel_size, b->ramdisk_size, b->dtb_size, (unsigned long long)b->total_size, want);

    boot.img_len = (size_t)((b->total_size + bs - 1) / bs * bs);
    if (!(boot.img = gk3_alloc_pages(boot.img_len))) {
        boot.read_err = true;
        gk3_snprintf(why, sizeof(why), "alloc %llu", (unsigned long long)boot.img_len);
        return why;
    }
    uint64_t t = gk3_ticks();
    if (disk.dev.read(disk.dev.ctx, p.first_lba, (uint32_t)(boot.img_len / bs), boot.img)) {
        boot.read_err = true;
        gk3_snprintf(why, sizeof(why), "read %s (%llu bytes): %s", name, (unsigned long long)boot.img_len,
                     gk3_efi_strerror(disk.ctx.last_err));
        goto bad;
    }
    uint64_t us_r = gk3_us_since(t);
    uint8_t got[20];
    t = gk3_ticks();
    e = gk3_bootimg_verify_id(b, boot.img, boot.img_len, got);
    uint64_t us_s = gk3_us_since(t);
    hex_str(got, 20, hx, sizeof(hx));
    if (e) {
        boot.bad = GK3_BOOTC_ID;
        gk3_snprintf(why, sizeof(why), "%s: SHA1(id) MISMATCH: header %s, computed %s", name, want, hx);
        goto bad;
    }
    gk3_logf("%s: read %llu.%llu ms, sha1(id) %llu.%llu ms: OK\n", name, MSF(us_r), MSF(us_s));

    const uint8_t *k = boot.img + b->kernel_off, *d = boot.img + b->dtb_off;
    if (k[0] != 'M' || k[1] != 'Z') {
        boot.bad = GK3_BOOTC_KERNEL;
        gk3_snprintf(why, sizeof(why), "%s: kernel is not a PE image (%02x %02x)", name, k[0], k[1]);
        goto bad;
    }
    gk3_logf("%s: kernel %s\n", name, !gk3_memcmp(k + 4, "zimg", 4) ? "EFI zboot PE" : "PE (EFI stub)");
    if (!b->ramdisk_size) {
        boot.bad = GK3_BOOTC_RAMDISK;
        gk3_snprintf(why, sizeof(why), "%s: no ramdisk", name);
        goto bad;
    }
    /* FDT 头：magic 0xd00dfeed、totalsize（大端）不超过段长 */
    uint32_t fdt_magic = (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3];
    uint32_t fdt_size = (uint32_t)d[4] << 24 | (uint32_t)d[5] << 16 | (uint32_t)d[6] << 8 | d[7];
    if (b->dtb_size < 40 || fdt_magic != 0xd00dfeedu || fdt_size > b->dtb_size || fdt_size < 40) {
        boot.bad = GK3_BOOTC_DTB;
        gk3_snprintf(why, sizeof(why), "%s: dtb is not a valid FDT (magic %08x size %u / %u)", name, fdt_magic,
                     fdt_size, b->dtb_size);
        goto bad;
    }
    boot.slot = slot;
    boot.bad = 0;
    return NULL;
bad:
    gk3_free_pages(boot.img, boot.img_len);
    boot.img = NULL;
    return why;
}

/* 这一槽已经读进来就直接用（分派时为看ramdisk读过），否则load_boot */
static const char *have_boot(unsigned slot)
{
    return boot.img && boot.slot == slot ? NULL : load_boot(slot);
}

/* load_boot读进来的那份boot_x的ramdisk里有没有want里的项（GK3_RD_*），同一份不重复解。
 * 正常启动只问first_stage_ramdisk/：新结构里它排在system/之前，解几KB就停；旧结构要解到底才知道没有
 * （实机上约0.2秒），只在回落到旧槽、刷了旧镜像这类情况下出现。recovery类请求还要找system/bin/recovery，
 * 排在它前面的/lib/firmware等都要解。认不出、解不开时没见到的项按"没有"处理：不加force_normal_boot，
 * recovery类请求进执行端；如果它其实是新结构，开出来的会是recovery而不是Android，所以记一条note。 */
static unsigned boot_has(unsigned want)
{
    static void *work;
    static const char *const comp_name[] = {"cpio", "gzip", "lz4"};
    gk3_rd_comp comp = (gk3_rd_comp)3;          /* GK3_EMAGIC时gk3_ramdisk_scan不写它 */
    unsigned found = 0;
    if ((boot.rd_known & want) == want)
        return boot.rd_found & want;
    if (!work && !(work = gk3_alloc_pages(GK3_RD_WORK_SIZE))) {
        anomaly("ramdisk: alloc %u bytes failed; boot_%c treated as the legacy layout", GK3_RD_WORK_SIZE,
                'a' + boot.slot);
        boot.rd_known |= want;
        return boot.rd_found & want;
    }
    uint64_t t = gk3_ticks();
    gk3_err e = gk3_ramdisk_scan(boot.img + boot.b.ramdisk_off, boot.b.ramdisk_size, work, want, &found, &comp);
    uint64_t us = gk3_us_since(t);
    const char *cn = (unsigned)comp < 3 ? comp_name[comp] : "unrecognised format";
    boot.rd_found |= found;
    if (e || (found & want) == want)
        boot.rd_known |= want;
    else
        boot.rd_known = GK3_RD_FIRST_STAGE | GK3_RD_RECOVERY;      /* 解到了底：没见到的就是没有 */
#define RD_STATE(bit) (boot.rd_found & (bit) ? "yes" : boot.rd_known & (bit) ? "no" : "not checked")
    if (e)
        notable("ramdisk: boot_%c ramdisk (%s, %u bytes): %s after %llu.%llu ms; first_stage_ramdisk/ %s, "
                "system/bin/recovery %s (what was not seen is treated as absent)", 'a' + boot.slot, cn,
                boot.b.ramdisk_size, gk3_strerror(e), MSF(us),
                RD_STATE(GK3_RD_FIRST_STAGE), RD_STATE(GK3_RD_RECOVERY));
    else
        gk3_logf("ramdisk: boot_%c %s: first_stage_ramdisk/ %s, system/bin/recovery %s [%llu.%llu ms]\n",
                 'a' + boot.slot, cn, RD_STATE(GK3_RD_FIRST_STAGE),
                 RD_STATE(GK3_RD_RECOVERY), MSF(us));
#undef RD_STATE
    return boot.rd_found & want;
}

/* ------------------------------------------------------------------ 执行端 */

static struct {
    const char *why;           /* 非 NULL = 这次进执行端 */
    const void *img;           /* fastboot.img（initrd）：嵌在本程序里，不释放 */
    size_t len;
    CHAR16 *cmdline16;
} ex;

/* 放掉准备好的执行端（又要改成启动 Android / recovery，或要换一个 why 重新准备） */
static void executor_drop(void)
{
    if (ex.cmdline16)
        gk3_free(ex.cmdline16);
    ex.img = NULL;
    ex.len = 0;
    ex.cmdline16 = NULL;
    ex.why = NULL;
}

/* 准备执行端：嵌在本程序里的 fastboot.img、同一个 boot_x 的内核（slot 不行就另一槽）、拼 cmdline。
 * 只读，不写盘。成功返回 NULL；失败返回原因（调用方照常启动 Android / fail-open）。 */
static const char *prepare_executor(const char *why, unsigned slot)
{
    static char err[400], base[GK3_BOOT_ARGS_SIZE + GK3_BOOT_EXTRA_ARGS_SIZE + 8], out[4096], mid[37];
    const char *e1;

    executor_drop();
    if (!FBIMG_LEN)
        return "this second stage was built without the executor (no FASTBOOT_IMG)";
    ex.img = gk3_fbimg;
    ex.len = FBIMG_LEN;
    const uint8_t *z = ex.img;
    if (ex.len < 18 || z[0] != 0x1f || z[1] != 0x8b) {
        gk3_snprintf(err, sizeof(err), "the embedded executor is not a gzip cpio (%02x %02x, %llu bytes)", z[0], z[1],
                     (unsigned long long)ex.len);
        goto bad;
    }
    gk3_logf("executor: embedded fastboot.img, %llu bytes\n", (unsigned long long)ex.len);
    /* 内核：先 slot（Android 这次本来要启动的 / active 槽），不行就另一槽（不再回落到 ESP 上的内核副本） */
    if ((e1 = have_boot(slot)) != NULL) {
        const char *e2;
        gk3_logf("executor: kernel from boot_%c failed (%s); trying boot_%c\n", 'a' + slot, e1, 'a' + (slot ^ 1));
        if ((e2 = load_boot(slot ^ 1)) != NULL) {
            gk3_snprintf(err, sizeof(err), "no usable kernel: boot_%c: %s / boot_%c: %s", 'a' + slot, e1,
                         'a' + (slot ^ 1), e2);
            goto bad;
        }
    }
    long bn = gk3_bootimg_cmdline(&boot.b, base, sizeof(base));
    if (bn < 0) {
        gk3_snprintf(err, sizeof(err), "boot_%c cmdline does not fit", 'a' + boot.slot);
        goto bad;
    }
    gk3_guid_str(misc.p.part_guid, mid);
    gk3_fastboot_args fa = {why, slot, GK3BOOT_VERSION, mid, disk.esp_uuid[0] ? disk.esp_uuid : NULL, opt.dispatch,
                            opt.fbtcp, g_serial[0] ? g_serial : NULL};
    gk3_err ge = gk3_cmdline_fastboot(base, &fa, out, sizeof(out));
    if (ge) {
        gk3_snprintf(err, sizeof(err), "gk3_cmdline_fastboot: %s", gk3_strerror(ge));
        goto bad;
    }
    size_t n = gk3_strlen(out);
    if (!(ex.cmdline16 = gk3_alloc((n + 1) * sizeof(CHAR16))) ||
        gk3_ascii_to_ucs2(out, (uint16_t *)ex.cmdline16, n + 1)) {
        gk3_snprintf(err, sizeof(err), "cmdline alloc / ucs2");
        goto bad;
    }
    gk3_logf("executor: kernel boot_%c, cmdline(%llu): %s\n", 'a' + boot.slot, (unsigned long long)n, out);
    ex.why = why;
    return NULL;
bad:
    ex.img = NULL;
    ex.len = 0;
    return err;
}

/* ------------------------------------------------------------------ 第三方 recovery（gk3.initrd） */

/* ESP 上第三方 recovery 的 initrd 上限。执行端的 fastboot.img 预算是 4 MiB；这份是 TWRP/OrangeFox 那种
 * 完整 ramdisk，实测 gaokun3 的 OrangeFox ramdisk 约 24.8 MB，留到 64 MiB。读到更大的就直接判定不可用，
 * 不去为一个离谱的大小分配内存。 */
#define FOX_INITRD_MAX (64u * 1024 * 1024)

static struct {
    void *img;                 /* ESP 上的 initrd（第三方 recovery） */
    size_t len;
} fox;

/* 把 gk3.initrd= 里的路径转成 UEFI 路径。规范化与合法性判定都放在 core（gk3_esp_path，可主机单测），
 * 这里只做一次转换。条目里写的是 ESP 根相对路径（与 BLS 条目的 linux/devicetree 同一写法），
 * 如 "fox/ramdisk.img" 或 "/fox/ramdisk.img"。 */
static bool fox_path(const char *in, CHAR16 *out, size_t cap)
{
    return gk3_esp_path(in, (uint16_t *)out, cap) == GK3_OK;
}

/* 读 ESP 上的第三方 recovery initrd。只读，不写盘。
 * 成功返回 NULL；失败返回原因（调用方回落到 boot_x 自带的 ramdisk 或 fail-open）。 */
static const char *prepare_fox(void)
{
    static char err[400];
    static CHAR16 path[160];

    if (!self_li)
        return "no LoadedImage (cannot reach the ESP)";
    if (!fox_path(opt.initrd, path, sizeof(path) / sizeof(path[0])))
        return "gk3.initrd is not a usable ESP path";
    uint64_t t = gk3_ticks();
    EFI_STATUS st = gk3_file_read(self_li->DeviceHandle, path, &fox.img, &fox.len, FOX_INITRD_MAX);
    if (EFI_ERROR(st)) {
        gk3_snprintf(err, sizeof(err), "%s: %s", opt.initrd,
                     st == EFI_NOT_FOUND ? "not on the ESP" : gk3_efi_strerror(st));
        return err;
    }
    /* 与执行端同一判据：只认 gzip 的 cpio。TWRP/OrangeFox 的 ramdisk 也是这个格式；
     * 认不出就不启动，免得把一个不是 ramdisk 的文件交给内核。 */
    const uint8_t *z = fox.img;
    if (fox.len < 18 || z[0] != 0x1f || z[1] != 0x8b) {
        gk3_snprintf(err, sizeof(err), "%s: not a gzip cpio (%02x %02x, %llu bytes)", opt.initrd, z[0], z[1],
                     (unsigned long long)fox.len);
        gk3_free_pages(fox.img, fox.len);
        fox.img = NULL;
        fox.len = 0;
        return err;
    }
    gk3_logf("fox: initrd %s %llu bytes [%llu.%llu ms]\n", opt.initrd, (unsigned long long)fox.len,
             MSF(gk3_us_since(t)));
    return NULL;
}

/* ------------------------------------------------------------------ 动作模式：GK3 记录 + 分派 */

static uint8_t g_rec[GK3_REC_SIZE];
static bool g_rec_frozen;              /* misc 里是以后格式的记录（版本号不是 1）：不重建、不写（README §3.3） */
static bool g_rec_prepared;            /* rec_prepare 做过：g_rec 是这次开机要写回的记录 */
static bool g_rec_written;             /* rec_write 写成过（rec_android、commit_*、rec_s1bad 等） */
static bool g_misc_failed;             /* 刚写 misc 失败就 fail-open（BCAB、check_boot 的不可启动标记）：不再写记录 */

static void rec_prepare(const uint8_t *m)
{
    const uint8_t *old = m + GK3_MISC_GK3_OFF;
    gk3_err re = gk3_rec_validate(old);
    if (re == GK3_EVERSION) {
        /* 以后的格式（刷回旧版 boot.img 时，旧版第二级读到的就是这种）：只在内存里用一份空记录，当作已迁移（否则分派会把
         * 一份正常的 BCB 当存量清掉），整次开机都不写回 */
        gk3_rec_init(g_rec);
        gk3_rec_set_flag(g_rec, GK3_REC_F_MIGRATED, true);
        g_rec_frozen = true;
        notable("gk3rec: the record at 8 KiB is a newer format (version %u): not rebuilt, not written in this boot",
                gk3_le16(old + 4));
    } else if (re) {
        /* 不是迁移（迁移只在分派开着时由 dispatch_clear 做）：只建一份空记录，不置迁移标记 */
        gk3_rec_init(g_rec);
        gk3_logf("gk3rec: new v1 record (was: %s%s); migration marker NOT set here\n", gk3_strerror(re),
                 gk3_is_zero(old, GK3_REC_SIZE) ? ", all zero" : ", NOT all zero");
        if (!gk3_is_zero(old, GK3_REC_SIZE))
            notable("gk3rec: 8 KiB area held non-zero data that is not a valid GK3 record (%s); overwriting",
                    gk3_strerror(re));
    } else {
        gk3_memcpy(g_rec, old, GK3_REC_SIZE);
    }
    /* 第一级拒绝并标为不可启动的槽（gk3.s1bad）：第一级不写记录，随这次开机写回的记录一起记下 */
    if (s1.via)
        for (unsigned k = 0; k < s1.i.n_bad; k++)
            gk3_rec_event_add(g_rec, GK3_EV_BOOT_CORRUPT, s1.i.bad[k].slot, s1.i.bad[k].why);
    g_rec_prepared = true;
}

/* 封签、写 misc+8 KiB、读回。写之前清掉停用的双系统字段（降级期间旧 HAL 写入的请求因此作废）；
 * 第二级版本块与本版不认识的字节原样带过 */
static gk3_err rec_write(const char *what)
{
    static uint8_t back[GK3_REC_SIZE];
    if (g_rec_frozen) {
        gk3_logf("gk3rec: NOT written (%s): the record is a newer format\n", what);
        return GK3_OK;
    }
    gk3_rec_clear_retired(g_rec);
    gk3_rec_seal(g_rec);
    gk3_err e = misc_write(GK3_MISC_GK3_OFF, g_rec, GK3_REC_SIZE, back);
    if (e)
        anomaly("gk3rec: write misc+0x2000 failed: %s (efi %s); continuing (the record is advisory)", gk3_strerror(e),
                gk3_efi_strerror(disk.ctx.last_err));
    else
        gk3_logf("gk3rec: written (%s), boot_streak=%u ok_streak=%u flags=0x%x (read back OK)\n", what,
                 gk3_rec_boot_streak(g_rec), gk3_rec_ok_streak(g_rec), gk3_rec_flags(g_rec));
    if (!e)
        g_rec_written = true;
    return e;
}

/* 不启动 Android 的出口不写 GK3 记录：boot_streak、分派计数都不动。第一级拒绝并标为不可启动的槽（gk3.s1bad，
 * rec_prepare 已把它们加进 g_rec）却只有这一次能记下 —— BCAB 里的标记是持久的，下一次第一级不再选它，也就不再报。
 * 有这几笔时写一次记录，别的不改。调用的地方：第三方 recovery 条目，按键菜单里的恢复模式、第三方 Recovery、其他系统、
 * 关机，以及 fail-open（rec_s1bad_failopen） */
static void rec_s1bad(const char *what)
{
    if (!opt.observe && s1.via && s1.i.n_bad)
        rec_write(what);
}

/* fail_open 调用（README §5.6）：fail-open 菜单里的每一项（重试、恢复模式、第三方 Recovery、其他系统、关机）都只经
 * fail_open 进来，在这里写一次就都记下了。只在记录已备好（rec_prepare）、这次运行还没写成过时写：rec_android、
 * commit_*、rec_s1bad 写过的不再写。fail_open 会从 fail-open 菜单里重入：每次运行只试一次。刚写 misc 失败的两处
 * （BCAB、check_boot 的不可启动标记）不写；以后格式的记录不写；观察模式不写（rec_s1bad） */
static void rec_s1bad_failopen(void)
{
    static bool once;
    if (once || !g_rec_prepared || g_rec_written || g_rec_frozen || g_misc_failed)
        return;
    once = true;
    rec_s1bad("fail-open");
}

/* 启动 Android 的那一次（动作模式）：boot_streak +1、ok_streak、回落事件、分派关时的 BCB 记录。bcb_done = 这份 BCB
 * 已被分派处理（清掉了），不再按"看到但没消费"记 */
static void rec_android(const uint8_t *m, const gk3_bcb_info *bi, const gk3_sel *s, bool bcb_done)
{
    uint8_t prev = gk3_rec_boot_streak(g_rec);
    uint8_t ok = prev ? gk3_rec_ok_streak(g_rec) : 0;   /* 上一次开机完成过（HAL 清了 boot_streak）⇒ 从 0 数 */
    bool confirmed = opt.force_slot < 0 && s->kind == GK3_SEL_BOOT && !s->decremented;
    gk3_rec_set_ok_streak(g_rec, confirmed ? (uint8_t)(ok == 255 ? 255 : ok + 1) : 0);
    uint8_t streak = gk3_rec_inc_boot_streak(g_rec);
    gk3_snprintf(g_streak, sizeof(g_streak), "%u", streak);
    /* last_slot：这次启动 Android 的槽，下次 BCAB 无效时作提示槽（第一级用同样的规则）。版本块不在时随之建一个 */
    gk3_rec_set_last_slot(g_rec, (uint8_t)(g_slot + 1));

    /* 回落：只在"进入回落"的那一次记事件、写 ESP 日志（之后 active 槽一直是那个 tries 0 的槽，每次都会算成回落） */
    bool fb = opt.force_slot < 0 && s->kind == GK3_SEL_BOOT && s->fallback;
    if (fb && !(gk3_rec_flags(g_rec) & GK3_REC_F_IN_FALLBACK)) {
        gk3_rec_event_add(g_rec, GK3_EV_FALLBACK, (uint8_t)g_slot, s->active);
        gk3_rec_set_flag(g_rec, GK3_REC_F_IN_FALLBACK, true);
        notable("fallback: active slot _%c is not bootable (tries exhausted, not marked successful) -> booting _%c; "
                "GK3 event fallback recorded", 'a' + s->active, 'a' + g_slot);
    } else if (fb) {
        gk3_logf("fallback: still on _%c (active _%c unbootable); already recorded\n", 'a' + g_slot, 'a' + s->active);
    } else {
        gk3_rec_set_flag(g_rec, GK3_REC_F_IN_FALLBACK, false);
    }

    /* BCB 看到了但没消费（分派关，或分派开但执行端不在）：同一份只记一次事件、写一次日志 */
    if (bi->kind == GK3_BCB_NONE || bcb_done) {
        gk3_rec_set_bcb_seen(g_rec, 0);
    } else {
        uint32_t crc = gk3_crc32(0, m, GK3_MISC_BCB_SIZE);
        if (!crc)
            crc = 1;                   /* 0 留给"没有" */
        if (gk3_rec_bcb_seen(g_rec) != crc) {
            gk3_rec_event_add(g_rec, GK3_EV_BCB_IGNORED, 0xff, (uint32_t)bi->kind);
            gk3_rec_set_bcb_seen(g_rec, crc);
            if (!opt.dispatch)
                notable("bcb: kind=%s command=\"%s\" present; dispatch is off: NOT consumed, NOT cleared, "
                        "booting Android (dispatch would: %s)", gk3_bcb_kind_name(bi->kind), bi->command,
                        bcb_would(bi->kind));
            else
                notable("bcb: kind=%s command=\"%s\" NOT consumed (executor unavailable), booting Android",
                        gk3_bcb_kind_name(bi->kind), bi->command);
        } else {
            gk3_logf("bcb: same BCB as before (crc %08x), still not consumed; already recorded\n", crc);
        }
    }
    rec_write("android");
}

/* 分派（动作模式、gk3.dispatch=1）对 BCB 的"清掉、照常启动"三种：迁移 / 未知命令 / wipe 上限。
 * BCB 先清（写后读回），清成了才把相应的标记 / 事件记进 g_rec —— 尤其迁移：BCB 没清掉就置了迁移标记，
 * 下一次会把一份存量 BCB 当成新请求执行，那正是迁移要防的事。返回 true = 清掉了。 */
static bool dispatch_clear(const uint8_t *m, const gk3_bcb_info *bi, const gk3_disp_plan *dp)
{
    if (bi->kind != GK3_BCB_NONE) {
        gk3_err e = bcb_clear_write();
        if (e) {
            anomaly("dispatch: clearing BCB \"%s\" (%s) failed: %s (efi %s); nothing recorded, booting Android",
                    bi->command, gk3_disp_name(dp->action), gk3_strerror(e), gk3_efi_strerror(disk.ctx.last_err));
            return false;
        }
    }
    switch (dp->action) {
    case GK3_DISP_MIGRATE:
        gk3_rec_migrate(g_rec, m, GK3_DISPATCH_VER);
        notable("migration: first run with dispatch on; existing BCB \"%s\" (%s) %s, NOT executed; "
                "marker set (dispatch_ver %u)", bi->command, gk3_bcb_kind_name(bi->kind),
                bi->kind == GK3_BCB_NONE ? "was empty" : "cleared", GK3_DISPATCH_VER);
        if (bi->kind != GK3_BCB_NONE)
            g_event = "bcb_dropped";
        break;
    case GK3_DISP_CLEAR:
        gk3_rec_event_add(g_rec, GK3_EV_BCB_DROPPED, 0xff, (uint32_t)bi->kind);
        g_event = "bcb_dropped";
        notable("dispatch: BCB \"%s\" (%s) is not a request we handle: cleared, booting Android", bi->command,
                gk3_bcb_kind_name(bi->kind));
        break;
    case GK3_DISP_WIPE_CAP:
        gk3_rec_event_add(g_rec, GK3_EV_WIPE_FAILED, 0xff, dp->count);
        gk3_rec_dispatch_reset(g_rec);
        g_event = "wipe_failed";
        notable("dispatch: the same wipe BCB entered the executor %u times without being cleared: cleared it, "
                "event wipe_failed, booting Android", dp->count - 1);
        break;
    default:
        break;
    }
    return true;
}

/* 进执行端之前的写：BCB（bootloader / fastboot / recovery 类先清）、GK3 记录（分派计数 / 事件）。
 * 不扣 tries、不加 boot_streak（执行端那一次不算 Android 的启动尝试）。 */
static void commit_executor(const gk3_bcb_info *bi, const gk3_disp_plan *dp, bool from_bcb)
{
    if (from_bcb && dp->clear_bcb_first) {
        gk3_err e = bcb_clear_write();
        if (e) {
            anomaly("executor: clearing BCB \"%s\" before entering failed: %s (efi %s); the executor clears it too",
                    bi->command, gk3_strerror(e), gk3_efi_strerror(disk.ctx.last_err));
        } else {
            gk3_logf("executor: BCB \"%s\" (%s) cleared before entering (read back OK)\n", bi->command,
                     gk3_bcb_kind_name(bi->kind));
            /* recovery_loop：计数作废。不然在执行端里刷好boot_x、fastboot reboot recovery写出的同一份BCB
             * （摘要相同）会接着从4数起，又被送回执行端 */
            if (dp->action == GK3_DISP_RECOVERY_LOOP)
                gk3_rec_dispatch_reset(g_rec);
        }
    }
    gk3_rec_set_bcb_seen(g_rec, 0);
    rec_write("executor");
}

static bool g_recovery;                /* 这一次启动boot_x里的recovery（不加force_normal_boot） */

/* 交给recovery之前的写：只有GK3记录（分派计数）。BCB不动，由recovery读、做完再清 */
static void commit_recovery(const gk3_bcb_info *bi, const gk3_disp_plan *dp)
{
    notable("recovery: BCB \"%s\" (%s) -> boot_%c's recovery, entry %u of %u; BCB left for the recovery; tries NOT "
            "decremented, boot_streak NOT counted", bi->command, gk3_bcb_kind_name(bi->kind), 'a' + g_slot, dp->count,
            GK3_RECOVERY_MAX_ENTRIES);
    gk3_rec_set_bcb_seen(g_rec, 0);
    rec_write("recovery");
    g_recovery = true;
    g_event = "recovery";
    gk3_logf("slot: _%c (event=%s)\n", 'a' + g_slot, g_event);
}

/* ------------------------------------------------------------------ 2''. 启动菜单（README §5.5）
 *
 * 只列这一次真的走得通的项，只在菜单要显示时才算：recovery 要选中槽的 boot_x 带 recovery，刷机模式要
 * 本程序带执行端、且至少一个槽的 boot_x 可用，第三方 Recovery 要 \EFI\gk3recovery\ramdisk.img 在、且选中槽的
 * boot_x 可用，其他系统要外层的 LoaderFeatures 有 CONFIG_TIMEOUT_ONE_SHOT。菜单里等人选，期间看门狗关着
 * （gk3_menu_run 关），选完重设。 */
#define FOX_INITRD "EFI/gk3recovery/ramdisk.img"     /* 第三方 Recovery 的固定位置（README §5.8） */

static bool g_slot_known;              /* 选过槽了（set_slot）：菜单可以看选中槽的 boot_x */
static bool g_pick_used;               /* gk3.menupick 已用在本次运行第一次要显示的菜单上 */
static bool g_menu_drawn;              /* 本次运行画过菜单：交给 Android 或 recovery 之前重画开机 Logo（README §5.10） */

static bool executor_present(void)
{
    return FBIMG_LEN > 0;
}

static unsigned menu_items(void)
{
    unsigned items = GK3_PICK_BIT(GK3_PICK_ANDROID) | GK3_PICK_BIT(GK3_PICK_POWEROFF);
    uint64_t f = 0;
    if (g_slot_known) {
        bool cur = !have_boot(g_slot);
        if (cur && boot_has(GK3_RD_FIRST_STAGE | GK3_RD_RECOVERY) == (GK3_RD_FIRST_STAGE | GK3_RD_RECOVERY))
            items |= GK3_PICK_BIT(GK3_PICK_RECOVERY);
        if (cur && self_li && !EFI_ERROR(gk3_file_exists(self_li->DeviceHandle, u"\\EFI\\gk3recovery\\ramdisk.img")))
            items |= GK3_PICK_BIT(GK3_PICK_FOX);
        if (executor_present() && (cur || !have_boot(g_slot ^ 1)))
            items |= GK3_PICK_BIT(GK3_PICK_FASTBOOT);
    }
    if (gk3_bli_features(&f) && (f & GK3_BLI_FEAT_CONFIG_TIMEOUT_ONE_SHOT))
        items |= GK3_PICK_BIT(GK3_PICK_OTHER);
    gk3_logf("menu: items");
    for (unsigned p = 0; p < GK3_PICK_COUNT; p++)
        if (items & GK3_PICK_BIT(p))
            gk3_logf(" %s", gk3_pick_name((gk3_pick)p));
    gk3_logf(" (t=%llu ms)\n", MS());
    return items;
}

/* 关机之前撤销这次运行预置的 LoaderEntryOneShot（README §5.7）：预置之后（含还在验证的开机一开始写的那一份）在启动
 * 菜单或 fail-open 菜单里关机（含 300 秒无输入、没有 GOP 时 60 秒后）时它还留着，下一次按电源键外层就直接启动这个条目，而不是它的默认项。仍是这次写下的值
 * （= LoaderEntrySelected）才删，否则是别人写的，不动；规则同执行端的 --clear-oneshot。删不掉只记
 * 异常，照常关机。冷复位（"启动 Android"、"其他系统"、boot_x 内容损坏标为不可启动后）不撤销：复位后外层读到它就
 * 删除，重试与第一级重新选槽要回到的正是这个条目。 */
static void undo_oneshot(void)
{
    static char cur[96];
    EFI_STATUS st;
    if (!g_oneshot[0])
        return;
    st = gk3_bli_get(u"LoaderEntryOneShot", cur, sizeof(cur));
    if (st == EFI_NOT_FOUND) {
        gk3_logf("oneshot: LoaderEntryOneShot (%s, written in this run) is already gone at power off\n", g_oneshot);
        return;
    }
    if (st == EFI_BUFFER_TOO_SMALL || (!EFI_ERROR(st) && str_cmp(cur, g_oneshot))) {
        gk3_logf("oneshot: LoaderEntryOneShot kept at power off: it is no longer %s (written in this run)\n",
                 g_oneshot);
        return;
    }
    if (EFI_ERROR(st)) {
        anomaly("oneshot: reading LoaderEntryOneShot before power off failed: %s; not deleted, the next power-on may "
                "start %s instead of the boot manager's default entry", gk3_efi_strerror(st), g_oneshot);
        return;
    }
    st = gk3_bli_set(u"LoaderEntryOneShot", NULL);
    if (EFI_ERROR(st))
        anomaly("oneshot: deleting LoaderEntryOneShot=%s before power off failed: %s; the next power-on starts that "
                "entry instead of the boot manager's default entry", g_oneshot, gk3_efi_strerror(st));
    else
        gk3_logf("oneshot: LoaderEntryOneShot=%s (written in this run) deleted before power off\n", g_oneshot);
}

static void __attribute__((noreturn)) power_off(const char *why)
{
    undo_oneshot();
    gk3_logf("gk3boot.result=poweroff (%s) t=%llu ms\n", why, MS());
    gk3_log_close(&g_log);
    gk3_rt->ResetSystem(EfiResetShutdown, EFI_SUCCESS, 0, NULL);
    for (;;)
        gk3_bs->Stall(1000000);
}

static bool g_s1_tried;                /* 第一级已为选中的槽扣过 tries、写回 BCAB、预置了 OneShot（gk3.s1tried=1） */
static uint8_t *g_bc;                  /* step_misc 里的 BCAB 副本（第一级扣过时就是它写回的那份） */

/* README §5.5：按键菜单里选了启动 Android 以外的项（恢复模式、刷机模式、第三方 Recovery、其他系统、关机，含 300 秒无输入
 * 关机）不扣 tries。第一级已为这一槽扣过（gk3.s1tried=1）时，在交接、冷复位或关机之前还回去：tries 加 1、写 BCAB、读回
 * 核对，ESP 日志里留一行；写不进去只记异常、照常往下走，这一次仍算扣过。只做一次。
 * 返回 0 = 不用还（第一级没扣），1 = 还回去了，-1 = 没还成 */
static int s1_refund(const char *what)
{
    static int done;                   /* 0 = 还没做；否则是上一次的结果 */
    static uint8_t back[32];
    uint8_t save[32], b = 0, a = 0;
    char hx[80];
    if (!g_s1_tried || opt.observe || !g_bc)
        return 0;
    if (done)
        return done;
    done = -1;
    gk3_memcpy(save, g_bc, 32);
    if (!gk3_bcab_refund_attempt(g_bc, s1.i.slot, &b, &a)) {
        anomaly("misc: %s: the try the first stage spent on _%c is NOT refunded: tries %u cannot be raised", what,
                'a' + s1.i.slot, b);
        return done;
    }
    gk3_err e = misc_write(GK3_MISC_BCAB_OFF, g_bc, 32, back);
    if (!e && gk3_bcab_validate(back))
        e = GK3_ECRC;
    if (e) {
        gk3_memcpy(g_bc, save, 32);
        anomaly("misc: %s: refunding the try the first stage spent on _%c (tries %u -> %u) failed: %s (efi %s); "
                "it stays spent", what, 'a' + s1.i.slot, b, a, gk3_strerror(e), gk3_efi_strerror(disk.ctx.last_err));
        return done;
    }
    hex_str(back, 32, hx, sizeof(hx));
    notable("misc: wrote +0x800: _%c tries %u -> %u, the try the first stage spent refunded (%s; read back OK, "
            "crc OK; bcab %s)", 'a' + s1.i.slot, b, a, what, hx);
    return done = 1;
}

/* 其他系统（README §5.5）：LoaderConfigTimeoutOneShot=menu-force（NV|BS|RT，UCS-2 加结尾 NUL，写后读回）后冷复位，外层显示
 * 菜单、不倒计时。不返回 EFI_SUCCESS（返回后的行为没有标准，Visor 会进 rescue shell）。写不进去时返回，调用方留在菜单里、
 * 菜单上方显示原因。观察模式同样写（这是用户选的）。key_menu：从按键菜单来，复位之前还回第一级扣的那一次（s1_refund） */
static void other_systems(bool key_menu)
{
    EFI_STATUS st = gk3_bli_set(u"LoaderConfigTimeoutOneShot", "menu-force");
    if (EFI_ERROR(st)) {
        anomaly("menu: other systems: writing LoaderConfigTimeoutOneShot=menu-force failed: %s; staying in the menu",
                gk3_efi_strerror(st));
        return;
    }
    if (key_menu) {
        (void)s1_refund("menu: other systems");
        rec_s1bad("menu-other");
    }
    gk3_logf("menu: other systems: LoaderConfigTimeoutOneShot=menu-force written (read back OK); "
             "ResetSystem(EfiResetCold) t=%llu ms\n", MS());
    gk3_log_close(&g_log);
    gk3_rt->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);
    for (;;)
        gk3_bs->Stall(1000000);
}

/* 菜单选了第三方 Recovery：等同 gk3.initrd=EFI/gk3recovery/ramdisk.img（不碰 BCB、不扣 tries、不计 boot_streak） */
static void use_fox(void)
{
    gk3_memcpy(opt.initrd, FOX_INITRD, sizeof(FOX_INITRD));
    g_fox = true;
    g_recovery = true;
    g_event = "fox";
}

/* 按键调出的菜单（动作模式、选槽之后、分派之前）。gk3.menupick 给出且这是本次运行第一次要显示的菜单：不画，当作选了
 * 这一项，它当时不可用就按"启动 Android"处理。"其他系统"写变量成功就冷复位，失败就留在菜单里、上方显示原因。 */
static gk3_pick menu_pick(void)
{
    gk3_menu_req rq = {menu_items(), opt.touchmap, opt.menudebug, NULL, false};
    for (;;) {
        gk3_pick p = GK3_PICK_ANDROID;
        if (opt.menupick >= 0 && !g_pick_used) {
            g_pick_used = true;
            p = (rq.items & GK3_PICK_BIT(opt.menupick)) ? (gk3_pick)opt.menupick : GK3_PICK_ANDROID;
            gk3_logf("menu: gk3.menupick=%s%s\n", gk3_pick_name((gk3_pick)opt.menupick),
                     p == (gk3_pick)opt.menupick ? "" : " (not available: start Android)");
        } else {
            g_menu_drawn = true;
            gk3_menu_end e = gk3_menu_run(&rq, &p);
            gk3_bs->SetWatchdogTimer(WATCHDOG_SEC, WATCHDOG_CODE, 0, NULL);
            if (e == GK3_MENU_NO_GOP) {
                gk3_logf("menu: no GOP, starting Android\n");
                return GK3_PICK_ANDROID;
            }
            if (e == GK3_MENU_IDLE) {
                (void)s1_refund("menu: no input for 300 s");
                rec_s1bad("menu-poweroff");
                power_off("menu: no input for 300 s");
            }
        }
        if (p != GK3_PICK_OTHER)
            return p;
        other_systems(true);                   /* 成功就不回来 */
        rq.var_failed = true;
    }
}

/* ------------------------------------------------------------------ 2'''. boot_x 损坏时换槽（README §5.3） */

static bool g_bcab_dirty;              /* check_boot 标了不可启动：即使没扣 tries 也要写 BCAB */

/* 选中的槽要启动 / 进执行端：g_slot 与 g_event */
static void set_slot(const gk3_sel *s)
{
    g_slot_known = true;
    if (opt.force_slot >= 0) {
        g_slot = (unsigned)opt.force_slot;
        g_event = "forced";
        return;
    }
    /* BCAB 无效：不经第一级时按提示槽；经第一级时是它加载第二级的那一槽（提示槽没有可用的第二级时它改用另一槽，
     * s1_selection 放在 s->slot 里） */
    g_slot = s->kind == GK3_SEL_BCAB_INVALID && !s1.via ? g_hint : s->slot;
    g_event = s->kind == GK3_SEL_BOOT && s->fallback ? "fallback" : s->kind == GK3_SEL_BCAB_INVALID ? "bcab_invalid"
                                                                                                  : "none";
}

/* 观察模式：只说会怎么做（boot_x 读进来的缓存 step_boot 照样用） */
static void would_check_boot(const gk3_sel *s)
{
    const char *e = have_boot(s->slot);
    if (!e)
        return;
    if (boot.read_err)
        gk3_logf("would (action): boot_%c read error (%s): fail-open, slot NOT marked unbootable\n", 'a' + s->slot, e);
    else
        gk3_logf("would (action): boot_%c content error (%s): %s (NOT done)\n", 'a' + s->slot, e,
                 s1.via ? "mark it unbootable (event boot_corrupt) and restart, the first stage selects again"
                        : "mark it unbootable (event boot_corrupt), select the slot again");
}

/* 动作模式、不强制槽、不是第三方 recovery：选中槽的 boot_x 先整份读进来（step_boot 复用这份缓存）。
 *   读取错误：不标记、不换槽，fail-open —— 可能只是这一次的故障，BCAB 里的标记却是持久的；
 *   内容错误、经第一级：本程序就来自这一槽，不在这里换槽 —— 记事件 boot_corrupt、标成不可启动、写 BCAB 与记录、
 *     预置 OneShot 后冷复位，由第一级重新选槽、加载另一槽自己的第二级；写不进去就 fail-open；
 *   内容错误、不经第一级：记事件 boot_corrupt、在 BCAB 副本里把这一槽标成不可启动（SetSlotAsUnbootable）、重新选槽，
 *     要写 BCAB（即使没扣 tries）。另一槽也是内容错误 → 同样标不可启动，按"两槽都不可启动"处理；
 *     另一槽是读取错误 → 不标，照常往下走（写 BCAB 后 step_boot 再读，仍失败则 fail-open）。 */
static void check_boot(uint8_t *copy, uint8_t merge, gk3_sel *s)
{
    char hx[80];
    if (s->kind != GK3_SEL_BOOT)
        return;
    const char *e = have_boot(s->slot);
    if (!e)
        return;
    unsigned bad = s->slot;
    if (boot.read_err)
        fail_open("boot", "%s (read error: slot _%c NOT marked unbootable)", e, 'a' + bad);
    if (s1.via) {
        static uint8_t bback[32];
        gk3_rec_event_add(g_rec, GK3_EV_BOOT_CORRUPT, (uint8_t)bad, boot.bad);
        gk3_bcab_set_unbootable(copy, bad);
        gk3_err we = misc_write(GK3_MISC_BCAB_OFF, copy, 32, bback);
        if (!we && gk3_bcab_validate(bback))
            we = GK3_ECRC;
        if (we) {
            g_misc_failed = true;
            fail_open("boot", "%s (marking _%c unbootable could not be written: %s)", e, 'a' + bad, gk3_strerror(we));
        }
        notable("boot_%c content error (%s): _%c marked unbootable, event boot_corrupt (aux %u); restarting so that "
                "the first stage selects the slot again", 'a' + bad, e, 'a' + bad, boot.bad);
        rec_write("boot-corrupt");
        /* 这次开机外层读到 OneShot 时已把它删了（这次可能就是按它进来的）：不预置的话复位后外层启动它的默认项，默认项
         * 是别的系统时，Android 要等用户手动选择（README §5.3、§5.7） */
        preset_oneshot("the restart");
        gk3_logf("gk3boot.result=boot-corrupt t=%llu ms; ResetSystem(EfiResetCold)\n", MS());
        gk3_log_close(&g_log);
        gk3_rt->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);
        for (;;)
            gk3_bs->Stall(1000000);
    }
    gk3_rec_event_add(g_rec, GK3_EV_BOOT_CORRUPT, (uint8_t)bad, boot.bad);
    gk3_bcab_set_unbootable(copy, bad);
    g_bcab_dirty = true;
    gk3_select_slot(copy, g_hint, merge, s);
    hex_str(copy, 32, hx, sizeof(hx));
    notable("boot_%c content error (%s): _%c marked unbootable, event boot_corrupt (aux %u); selected again: %s slot=_%c "
            "active=_%c fallback=%u (bcab %s)", 'a' + bad, e, 'a' + bad, boot.bad, selk[s->kind], 'a' + s->slot,
            'a' + s->active, s->fallback, hx);
    if (s->kind != GK3_SEL_BOOT || !(e = have_boot(s->slot)))
        return;
    if (boot.read_err) {
        notable("boot_%c read error (%s): not marked; trying it again after writing BCAB", 'a' + s->slot, e);
        return;
    }
    gk3_rec_event_add(g_rec, GK3_EV_BOOT_CORRUPT, (uint8_t)s->slot, boot.bad);
    gk3_bcab_set_unbootable(copy, s->slot);
    notable("boot_%c content error too (%s): _%c marked unbootable, event boot_corrupt (aux %u); neither slot is "
            "bootable", 'a' + s->slot, e, 'a' + s->slot, boot.bad);
    s->kind = GK3_SEL_NOSLOT;
    s->decremented = false;
}

/* ------------------------------------------------------------------ 2'. step_misc */

/* 经第一级：用它的选槽结果，不再调用 gk3_select_slot（第一级扣过 tries 之后再选，tries 到 0 的槽会被换掉）。
 * active 与回落仍按 BCAB 算。第一级没扣、这一槽未标成功时照 gk3_select_slot 的做法在 bc 上扣一次（第一级只在 BCB
 * 为空时扣：BCB 被清掉、改为启动 Android 的那几种在这里补上；进 recovery、执行端的那一次不写 bc，等于没扣）。
 * 扣过的槽 decremented 为 true（ok_streak 与 bootloop 的判断照旧把它当作未确认槽的尝试）。 */
static void s1_selection(uint8_t *bc, gk3_sel *s)
{
    gk3_sel t;
    gk3_memset(s, 0, sizeof(*s));
    gk3_s1_select(bc, g_hint, GK3_MERGE_NONE, false, &t);      /* 只为 active */
    s->active = t.kind == GK3_SEL_BCAB_INVALID ? s1.i.slot : t.active;
    s->slot = s1.i.slot;
    s->bcab_err = t.bcab_err;
    switch (s1.i.sel) {
    case GK3_S1SEL_BCAB_INVALID:
        s->kind = GK3_SEL_BCAB_INVALID;
        return;
    case GK3_S1SEL_NOSLOT:
        s->kind = GK3_SEL_NOSLOT;
        return;
    case GK3_S1SEL_MERGING:
        s->kind = GK3_SEL_MERGING;
        return;
    case GK3_S1SEL_FORCED:
        s->kind = GK3_SEL_BOOT;                                /* gk3.slot 照旧由 opt.force_slot 处理：不扣、不写 */
        return;
    default:
        break;
    }
    if (t.kind == GK3_SEL_BCAB_INVALID) {
        /* 第一级选的时候 BCAB 还有效，现在读到的无效：不在无效的 BCAB 上扣，按 BCAB 无效处理 */
        s->kind = GK3_SEL_BCAB_INVALID;
        return;
    }
    s->kind = GK3_SEL_BOOT;
    s->fallback = s->slot != s->active;
    if (s1.i.tried) {
        gk3_slot_info si;
        gk3_bcab_get_slot(bc, s->slot, &si);
        g_s1_tried = true;
        s->decremented = true;
        s->tries_before = (uint8_t)(si.tries + 1);
        s->tries_after = si.tries;
        return;
    }
    s->decremented = gk3_bcab_mark_attempt(bc, s->slot, &s->tries_before, &s->tries_after);
}

static void step_misc(void)
{
    char hx[80];
    part("misc", &misc.p);
    uint32_t bs = disk.dev.block_size;
    misc.blocks = misc.p.last_lba - misc.p.first_lba + 1;
    uint64_t pbytes = misc.blocks * bs;
    if (pbytes < GK3_MISC_READ_SIZE)
        fail_open("misc", "misc is only %llu bytes (< 64 KiB)", (unsigned long long)pbytes);
    uint8_t *m = gk3_alloc_pages(GK3_MISC_READ_SIZE);
    if (!m || !(misc.scratch = gk3_alloc_pages(2 * bs)))
        fail_open("misc", "alloc");
    uint64_t t = gk3_ticks();
    if (disk.dev.read(disk.dev.ctx, misc.p.first_lba, GK3_MISC_READ_SIZE / bs, m))
        fail_open("misc", "read misc (p%u, 64 KiB): %s", misc.p.index, gk3_efi_strerror(disk.ctx.last_err));
    gk3_logf("misc: p%u read 64 KiB [%llu.%llu ms]\n", misc.p.index, MSF(gk3_us_since(t)));

    /* BCB */
    gk3_bcb_info bi;
    gk3_bcb_classify(m, &bi);
    gk3_logf("bcb: kind=%s command=\"%s\" args=%u\n", gk3_bcb_kind_name(bi.kind), bi.command, bi.n_args);
    /* GK3 记录与首跑迁移 */
    const uint8_t *rec = m + GK3_MISC_GK3_OFF;
    gk3_err re = gk3_rec_validate(rec);
    bool migrated = !re && gk3_rec_migrated(rec);
    if (re)
        gk3_logf("gk3rec: %s\n", gk3_strerror(re));
    else
        gk3_logf("gk3rec: valid%s boot_streak=%u ok_streak=%u flags=0x%x\n", migrated ? " migrated" : " not-migrated",
                 gk3_rec_boot_streak(rec), gk3_rec_ok_streak(rec), gk3_rec_flags(rec));
    /* last_slot 作 BCAB 无效时的提示槽（第一级用同样的规则） */
    uint8_t last = re ? 0 : gk3_rec_last_slot(rec);
    if (opt.hint >= 0)
        g_hint = (unsigned)opt.hint;
    else if (last)
        g_hint = last - 1u;
    else
        g_hint = 0;
    gk3_logf("hint: _%c (%s)\n", 'a' + g_hint, opt.hint >= 0 ? "gk3.hint" : last ? "last_slot" : "default");
    if (opt.observe) {
        if (opt.action[0])
            gk3_logf("would (action): gk3.action=%s -> executor (NOT done)\n", opt.action);
        else if (!migrated)
            gk3_logf("would (action): first-run migration: %sset marker (NOT done)\n",
                     bi.kind == GK3_BCB_NONE ? "BCB empty, " : "clear BCB without executing it, ");
        else
            gk3_logf("would (action): BCB -> %s (NOT done)\n", bcb_would(bi.kind));
    }

    /* BCAB + virtual_ab → 选槽（README §5.2）；在副本上算，动作模式下写回的就是这份副本 */
    const uint8_t *bc = m + GK3_MISC_BCAB_OFF;
    gk3_err be = gk3_bcab_validate(bc);
    hex_str(bc, 32, hx, sizeof(hx));
    gk3_logd("bcab_raw: %s\n", hx);
    gk3_logf("bcab: %s", be ? gk3_strerror(be) : "valid");
    if (!be)
        for (unsigned i = 0; i < 2; i++) {
            gk3_slot_info si;
            gk3_bcab_get_slot(bc, i, &si);
            gk3_logf("  _%c=%u/%u%s%s", 'a' + i, si.priority, si.tries, si.successful ? "/ok" : "",
                     gk3_slot_bootable(&si) ? "" : "/unbootable");
        }
    gk3_logf("\n");
    gk3_vab v;
    gk3_vab_parse(m + GK3_MISC_SYSTEM_OFF, &v);
    uint8_t merge = v.valid ? v.merge_status : GK3_MERGE_UNKNOWN;
    gk3_logf("vab: %s merge_status=%u source=_%c\n", v.valid ? "valid" : "invalid", v.merge_status,
             v.source_slot < 2 ? 'a' + v.source_slot : '?');

    static uint8_t copy[32], back[32];
    gk3_sel s;
    gk3_memcpy(copy, bc, 32);
    g_bc = copy;
    if (s1.via)
        s1_selection(copy, &s);
    else
        gk3_select_slot(copy, g_hint, merge, &s);
    gk3_logf("decision: %s slot=_%c active=_%c fallback=%u%s\n", selk[s.kind], 'a' + s.slot, 'a' + s.active,
             s.fallback, s1.via ? " (from the first stage)" : "");
    if (opt.observe) {
        if (s.decremented) {
            hex_str(copy, 32, hx, sizeof(hx));
            gk3_logf("would (action): write misc+0x800: _%c tries %u -> %u (NOT written; new bcab %s)\n", 'a' + s.slot,
                     s.tries_before, s.tries_after, hx);
        } else if (s.kind == GK3_SEL_BOOT) {
            gk3_logf("would (action): no misc write (slot already successful)\n");
        }
        gk3_logf("would (action): GK3 boot_streak +1 (NOT written)\n");
        if (opt.force_slot < 0 && !g_fox && s.kind == GK3_SEL_BOOT)
            would_check_boot(&s);
    }

    /* 要启动 / 进执行端的槽 */
    set_slot(&s);
    if (opt.force_slot >= 0)
        gk3_logf("slot: _%c (forced by gk3.slot; decision above is %s _%c)\n", 'a' + g_slot, selk[s.kind],
                 'a' + s.slot);

    /* gk3.initrd 给了：进入第三方 recovery（TWRP/OrangeFox）。
     *
     * 为什么这样做：这类 recovery 不在任何 boot 分区里，而是 ESP 上的独立 ramdisk，由本仓库部署的条目启动。
     * 在普通设备上 recovery 的槽号由 bootloader 按 BCAB 注入，recovery 请求哪个槽就打开哪个槽的
     * super 元数据；而这种独立条目如果把 androidboot.slot_suffix 写死成一个常量，OTA 换槽之后它就和设备
     * 实际的活跃槽脱钩，recovery 会按过时的槽去读逻辑分区元数据，挂载必然失败（本机 A 槽的 bad geometry
     * 就是这样暴露出来的）。这里把槽的决定收回入口：用同一套 BCAB 选槽结果注入 cmdline，条目里不再写
     * slot_suffix，换槽后自动跟随。
     *
     * 与正常启动的区别：这是"进 recovery"，不是启动 Android，所以
     *   - 不碰 BCB（recovery 自己按需读，本入口不为它清任何请求）；
     *   - 不扣 tries_remaining、不计 boot_streak（交给 recovery 一律不计数）；
     *   - 不追加 androidboot.force_normal_boot（带上反而会启动 Android）。
     * 内核与 DTB 仍取自当前槽的 boot_x —— 内核跟着 OTA 走，不会停在旧版本。 */
    if (g_fox) {
        g_recovery = true;
        g_event = "fox";
        gk3_logf("fox: boot the third-party recovery %s with boot_%c's kernel, androidboot.slot_suffix=_%c "
                 "(BCB/tries/streak untouched)\n",
                 opt.initrd, 'a' + g_slot, 'a' + g_slot);
        if (!opt.observe && s1.via && s1.i.n_bad) {
            rec_prepare(m);                    /* 只为第一级拒绝的槽（rec_s1bad） */
            rec_s1bad("fox");
        }
        gk3_free_pages(m, GK3_MISC_READ_SIZE);
        return;
    }

    /* —— 动作模式：执行端的去向 —— */
    bool bcb_done = false;
    if (!opt.observe) {
        static uint8_t rec_save[GK3_REC_SIZE];
        gk3_disp_plan dp;
        const char *why = NULL;
        bool from_bcb = false;
        uint8_t ok_prev = 0;

        gk3_memset(&dp, 0, sizeof(dp));
        rec_prepare(m);
        if (opt.force_slot < 0) {
            check_boot(copy, merge, &s);           /* README §5.3：可能换槽、标不可启动，或 fail-open / 复位 */
            set_slot(&s);
            /* 两槽都不可启动 / 合并中不许换槽：只能进执行端。执行端不可用（或分派关着）时 Android 无法启动 ——
             * 在按键菜单之前就 fail-open：fail-open 菜单有同样的项，还在上方说明原因（gk3.menupick 也用在它上面） */
            if (s.kind == GK3_SEL_NOSLOT || s.kind == GK3_SEL_MERGING) {
                const char *w = s.kind == GK3_SEL_NOSLOT ? "noslot" : "merging", *xe;
                if (!opt.dispatch && !opt.action[0])
                    fail_open("decision", "%s: %s; executor not used (dispatch off)", w,
                              s.kind == GK3_SEL_NOSLOT ? "neither slot is bootable"
                                                       : "active slot not bootable while a snapshot merge is in progress");
                if ((xe = prepare_executor(w, g_slot)) != NULL)
                    fail_open("decision", "%s: the executor (why=%s) is unavailable: %s", selk[s.kind], w, xe);
                executor_drop();                   /* 只是看看能不能用：真正进哪个 why 由下面的分派定 */
            }
        }
        gk3_memcpy(rec_save, g_rec, GK3_REC_SIZE);
        gk3_pick pick = g_menu ? menu_pick() : GK3_PICK_ANDROID;
        /* 按 s1_refund 的结果（-1 没还成 / 0 不用还 / 1 还回去了）说 tries */
        static const char *const untouched[] = {"BCB / streak untouched, the first stage's try NOT refunded",
                                                "BCB / tries / streak untouched",
                                                "BCB / streak untouched, the first stage's try refunded"};
        switch (pick) {
        case GK3_PICK_RECOVERY:
            /* 同第三方 recovery 那条（g_fox）的约定：不碰 BCB、不扣 tries、不计 boot_streak */
            g_recovery = true;
            g_event = "menu-recovery";
            notable("menu: recovery -> boot_%c's recovery; %s", 'a' + g_slot,
                    untouched[s1_refund("menu: recovery") + 1]);
            rec_s1bad("menu-recovery");
            gk3_logf("slot: _%c (event=%s)\n", 'a' + g_slot, g_event);
            gk3_free_pages(m, GK3_MISC_READ_SIZE);
            return;
        case GK3_PICK_FOX:
            use_fox();
            notable("menu: third-party recovery -> %s with boot_%c's kernel; %s", FOX_INITRD, 'a' + g_slot,
                    untouched[s1_refund("menu: third-party recovery") + 1]);
            rec_s1bad("menu-fox");
            gk3_logf("slot: _%c (event=%s)\n", 'a' + g_slot, g_event);
            gk3_free_pages(m, GK3_MISC_READ_SIZE);
            return;
        case GK3_PICK_POWEROFF:
            (void)s1_refund("menu: power off");
            rec_s1bad("menu-poweroff");
            power_off("menu: power off");
        default:
            break;
        }
        if (opt.action[0]) {
            why = opt.action;               /* 专用条目：用户在外层菜单里选的，不看分派开关、不碰 BCB */
        } else if (pick == GK3_PICK_FASTBOOT) {
            why = "fastboot";
        } else if (opt.dispatch) {
            /* recovery类请求：先看这一槽的boot_x带不带recovery（迁移之前的BCB只清不执行，不用看） */
            bool rab = false;
            if (gk3_bcb_for_recovery(bi.kind) && gk3_rec_migrated(g_rec)) {
                const char *le = have_boot(g_slot);
                if (le)
                    gk3_logf("dispatch: boot_%c not usable for recovery (%s)\n", 'a' + g_slot, le);
                else
                    rab = boot_has(GK3_RD_FIRST_STAGE | GK3_RD_RECOVERY) ==
                          (GK3_RD_FIRST_STAGE | GK3_RD_RECOVERY);
            }
            gk3_dispatch_plan(&bi, g_rec, (uint8_t)g_slot, rab, &dp);
            gk3_logf("dispatch: action=%s why=%s count=%u%s\n", gk3_disp_name(dp.action), gk3_bcb_kind_name(dp.why),
                     dp.count, dp.clear_bcb_first ? " clear_bcb_first" : "");
            switch (dp.action) {
            case GK3_DISP_MIGRATE:
            case GK3_DISP_CLEAR:
            case GK3_DISP_WIPE_CAP:
                if (dispatch_clear(m, &bi, &dp))
                    bcb_done = true;
                else
                    gk3_memcpy(g_rec, rec_save, GK3_REC_SIZE);
                break;
            case GK3_DISP_EXECUTOR:
                why = gk3_bcb_kind_name(dp.why);
                from_bcb = true;
                break;
            case GK3_DISP_RECOVERY:
                commit_recovery(&bi, &dp);
                gk3_free_pages(m, GK3_MISC_READ_SIZE);
                return;
            case GK3_DISP_RECOVERY_LOOP:
                why = "recovery_loop";
                from_bcb = true;
                break;
            case GK3_DISP_NONE:
                break;
            }
            if (!why && opt.force_slot < 0 && s.kind == GK3_SEL_NOSLOT)
                why = "noslot";
            if (!why && opt.force_slot < 0 && s.kind == GK3_SEL_MERGING)
                why = "merging";
            /* bootloop：已确认的槽连续 N 次没走到开机完成（HAL 没清 boot_streak）⇒ 这一次去执行端菜单 */
            ok_prev = gk3_rec_boot_streak(g_rec) ? gk3_rec_ok_streak(g_rec) : 0;
            if (!why && opt.force_slot < 0 && s.kind == GK3_SEL_BOOT && !s.decremented &&
                ok_prev >= GK3_BOOTLOOP_THRESHOLD)
                why = "bootloop";
        }
        if (why) {
            const char *err = prepare_executor(why, g_slot);
            if (!err) {
                if (!str_cmp(why, "bootloop")) {
                    gk3_rec_event_add(g_rec, GK3_EV_BOOTLOOP, (uint8_t)g_slot, ok_prev);
                    gk3_rec_set_ok_streak(g_rec, 0);
                } else if (!str_cmp(why, "noslot")) {
                    gk3_rec_event_add(g_rec, GK3_EV_NOSLOT, 0xff, s.active);
                } else if (!str_cmp(why, "merging")) {
                    gk3_rec_event_add(g_rec, GK3_EV_REFUSED_MERGING, (uint8_t)s.slot, GK3_MERGE_MERGING);
                } else if (!str_cmp(why, "recovery_loop")) {
                    gk3_rec_event_add(g_rec, GK3_EV_RECOVERY_LOOP, (uint8_t)g_slot, (uint32_t)dp.why);
                }
                /* 按键菜单里选的刷机模式：第一级扣过的那一次还回去（s1_refund） */
                static const char *const tries[] = {"the first stage's try NOT refunded", "tries NOT decremented",
                                                    "the first stage's try refunded"};
                int rf = pick == GK3_PICK_FASTBOOT ? s1_refund("menu: fastboot") : 0;
                notable("executor: why=%s%s slot=_%c (kernel boot_%c); %s, boot_streak NOT counted", why,
                        from_bcb ? " (from BCB)" : opt.action[0] ? " (gk3.action)" : "", 'a' + g_slot,
                        'a' + boot.slot, tries[rf + 1]);
                commit_executor(&bi, &dp, from_bcb);
                gk3_free_pages(m, GK3_MISC_READ_SIZE);
                return;
            }
            /* 执行端缺失 / 读不出：照常启动 Android，不消费 BCB（分派计数也不记：用进来之前的那份记录） */
            gk3_memcpy(g_rec, rec_save, GK3_REC_SIZE);
            if (s.kind == GK3_SEL_NOSLOT || s.kind == GK3_SEL_MERGING)
                fail_open("decision", "%s: the executor (why=%s) is unavailable: %s", selk[s.kind], why, err);
            /* 用户自己选的（启动菜单的刷机模式、gk3.action 专用条目）：改启动 Android 就违背了这个选择。BCB 与 bootloop
             * 不在此列：BCB 不消费，fail-open 会在每次开机重现 */
            if (pick == GK3_PICK_FASTBOOT || opt.action[0])
                fail_open("executor", "%s", err);
            if (dp.action == GK3_DISP_RECOVERY_LOOP) {
                /* 截止之后不再交给recovery：留着BCB只会每次开机都走到这里，init也不会覆盖已有的命令
                 * （adb reboot recovery因此失效）。同wipe上限：入口自己清、记事件、计数作废、照常启动 */
                gk3_err ce = bcb_clear_write();
                if (ce) {
                    anomaly("recovery_loop: the executor is unavailable (%s) and clearing BCB \"%s\" failed: %s "
                            "(efi %s); booting Android", err, bi.command, gk3_strerror(ce),
                            gk3_efi_strerror(disk.ctx.last_err));
                } else {
                    gk3_rec_event_add(g_rec, GK3_EV_RECOVERY_LOOP, (uint8_t)g_slot, (uint32_t)dp.why);
                    gk3_rec_dispatch_reset(g_rec);
                    bcb_done = true;
                    g_event = "recovery_loop";
                    notable("recovery_loop: the same BCB \"%s\" (%s) went to the recovery %u times without being "
                            "cleared and the executor is unavailable (%s): cleared it, event recovery_loop, booting "
                            "Android", bi.command, gk3_bcb_kind_name(bi.kind), dp.count - 1, err);
                }
            } else {
                /* 按设计处理掉的情况（部署里没有执行端是合法状态）："note:" 而不是 "!!" */
                notable("executor (why=%s) unavailable: %s -- booting Android instead%s", why, err,
                        from_bcb ? " (BCB left as is)" : "");
            }
        }
    }

    /* 不进执行端：Android（两槽都不可启动 / 合并中不许换槽而执行端没用上 → fail-open） */
    if (opt.force_slot < 0) {
        if (s.kind == GK3_SEL_NOSLOT)
            /* 本该进执行端（why=noslot）；分派关 / 观察模式 */
            fail_open("decision", "noslot: neither slot is bootable; executor not used (%s)",
                      opt.observe ? "observe mode" : "dispatch off");
        if (s.kind == GK3_SEL_MERGING)
            /* 合并中不换槽 —— 不回落到另一槽 */
            fail_open("decision", "merging: active slot _%c is not bootable while a snapshot merge is in progress; "
                      "refusing to fall back to _%c; executor not used (%s)", 'a' + s.slot,
                      'a' + (s.slot ^ 1), opt.observe ? "observe mode" : "dispatch off");
        if (s.kind == GK3_SEL_BCAB_INVALID && !opt.observe)
            notable("bcab invalid (%s): booting %s _%c without writing misc (the HAL re-initialises it)",
                    gk3_strerror(s.bcab_err), g_slot == g_hint ? "hint" : "the first stage's slot", 'a' + g_slot);
        gk3_logf("slot: _%c (event=%s)\n", 'a' + g_slot, g_event);
    }

    if (!opt.observe) {
        /* 1) 扣 tries、check_boot 的不可启动标记：写 → Flush → 读回比对；写不进去就不启动这一槽
         *    （没扣到 tries 的未确认槽可能一直起不来） */
        if (((s.decremented && !g_s1_tried) || g_bcab_dirty) && opt.force_slot < 0) {
            gk3_err e = misc_write(GK3_MISC_BCAB_OFF, copy, 32, back);
            if (!e && gk3_bcab_validate(back))
                e = GK3_ECRC;
            if (e) {
                g_misc_failed = true;
                fail_open("misc-write", "BCAB _%c tries %u -> %u%s: %s (efi %s)", 'a' + s.slot, s.tries_before,
                          s.tries_after, g_bcab_dirty ? ", the other slot marked unbootable" : "", gk3_strerror(e),
                          gk3_efi_strerror(disk.ctx.last_err));
            }
            hex_str(back, 32, hx, sizeof(hx));
            if (s.decremented) {
                gk3_logf("misc: wrote +0x800: _%c tries %u -> %u%s (read back OK, crc OK; bcab %s)\n", 'a' + s.slot,
                         s.tries_before, s.tries_after, g_bcab_dirty ? ", the other slot marked unbootable" : "", hx);
                /* 扣了 tries，这一槽还在验证（README §5.7）。从这里到 Android 开机完成之间的崩溃、看门狗复位、断电，外层都要
                 * 回到这个条目继续扣、回落；扣完立即写，交接与内核早期的失败也算在内。开机完成时由 HAL 删除 */
                preset_oneshot("the rest of this boot (the slot is still being verified)");
            } else
                gk3_logf("misc: wrote +0x800: _%c marked unbootable (read back OK, crc OK; bcab %s)\n",
                         'a' + (s.slot ^ 1), hx);
            if (s.decremented && !s.tries_after)
                gk3_logf("misc: _%c now tries 0 and not successful = unbootable (the SetSlotAsUnbootable state); "
                         "unless Android marks it successful, the next boot falls back to _%c\n",
                         'a' + s.slot, 'a' + (s.slot ^ 1));
        } else {
            gk3_logf("misc: BCAB not written (%s)\n", opt.force_slot >= 0 ? "forced slot"
                                                      : g_s1_tried ? "the first stage already decremented the tries"
                                                      : s.kind == GK3_SEL_BOOT ? "slot already successful"
                                                                               : "BCAB invalid");
        }
        /* 2) GK3 记录 */
        rec_android(m, &bi, &s, bcb_done);
    }
    gk3_free_pages(m, GK3_MISC_READ_SIZE);
}

static void step_boot(void)
{
    const char *e = have_boot(g_slot);
    if (e)
        fail_open("boot", "%s", e);
}

/* ------------------------------------------------------------------ 4. cmdline（README §5.4） */

static CHAR16 *g_cmdline16;

static void step_cmdline(void)
{
    static char base[GK3_BOOT_ARGS_SIZE + GK3_BOOT_EXTRA_ARGS_SIZE + 8], out[4096];
    /* 经第一级时多 s1；带执行端时多 executor（HAL 据此决定"重启到 Fastboot"能不能用） */
    gk3_android_args a = {
        .slot = g_slot,
        .bootloader = "gk3boot-" GK3BOOT_VERSION,
        .event = g_event,
        .s1 = s1.via ? s1.i.s1ver : NULL,
        .mode = opt.observe ? "observe" : "action",
        .streak = !opt.observe && g_streak[0] ? g_streak : NULL,
        .dispatch = !opt.observe && opt.dispatch ? "1" : NULL,
        .executor = executor_present(),
        .serialno = g_serial[0] ? g_serial : NULL,
    };
    long bn = gk3_bootimg_cmdline(&boot.b, base, sizeof(base));
    if (bn < 0)
        fail_open("cmdline", "boot.img cmdline does not fit");
    /* recovery-as-boot：正常启动要带force_normal_boot，不带就是recovery（AOSP的约定：boot镜像的cmdline里不写它） */
    a.force_normal_boot = !g_recovery && boot_has(GK3_RD_FIRST_STAGE);
    /* README §5.10：正常启动 Android 时屏幕上不出现文字（内核不建 DRM 客户端、EFI stub 不打字），开机 Logo 留到
     * SurfaceFlinger；recovery 与第三方 Recovery 照旧（它们的界面是否依赖 fbdev 未确认） */
    a.quiet_screen = !g_recovery && !g_fox;
    gk3_err e = gk3_cmdline_android(base, &a, out, sizeof(out));
    if (e)
        fail_open("cmdline", "gk3_cmdline_android: %s", gk3_strerror(e));
    size_t n = gk3_strlen(out);
    if (!(g_cmdline16 = gk3_alloc((n + 1) * sizeof(CHAR16))))
        fail_open("cmdline", "alloc");
    e = gk3_ascii_to_ucs2(out, (uint16_t *)g_cmdline16, n + 1);
    if (e)
        fail_open("cmdline", "ucs2: %s", gk3_strerror(e));
    gk3_logf("cmdline.base(%ld): %s\n", bn, base);
    gk3_logf("cmdline(%llu): %s\n", (unsigned long long)n, out);
}

/* ------------------------------------------------------------------ 5. 交接与 fail-open 菜单 */

/* README §5.7：交给 boot_x 里的 recovery、执行端、第三方 Recovery 之前，fail-open 菜单的"启动 Android"冷复位之前，
 * 发现 boot_x 内容损坏、标为不可启动后冷复位之前（check_boot），以及动作模式下还在验证的开机（扣了选中槽的 tries，
 * 写完 BCAB 就写；第一级已扣过时它已预置，这里由 adopt_s1_oneshot 记下；开机完成时由 HAL 删除），把 LoaderEntryOneShot 写成
 * 外层这次开机写下的 LoaderEntrySelected（只用标准变量与外层自己给的 ID）。从那里重启仍回到这个条目，不进外层的默认项
 * （可能是别的系统，例如恢复出厂设置之后）。外层读到 OneShot 就删，所以每次开机都要写；同一次运行里已经写过、值还在
 * 时不再写（省一次 NV 写入）。
 * 不写的情况（只记日志）：专用条目（它的 ID 就是专用条目自己，从执行端重启会再进执行端）；外层的 LoaderFeatures 没有
 * ENTRY_ONESHOT（不会消费它，写了就一直留着）；没有 LoaderEntrySelected，或它不是 ASCII（gk3_bli_get 把非 ASCII 记成
 * '?'，照写就成了另一个 ID）。写不进去只记异常，照常交接 / 复位。观察模式只在用户从 fail-open 菜单里选了项时写。
 * 写下的值记在 g_oneshot：在 gk3boot 的菜单或 fail-open 菜单里关机时由 undo_oneshot 撤销。 */
static void preset_oneshot(const char *before)
{
    static char sel[96];
    uint64_t f = 0;
    EFI_STATUS st;
    if (g_dedicated) {
        gk3_logf("oneshot: LoaderEntryOneShot not written before %s: dedicated entry (%s)\n", before, g_dedicated);
        return;
    }
    if (!gk3_bli_features(&f) || !(f & GK3_BLI_FEAT_ENTRY_ONESHOT)) {
        gk3_logf("oneshot: LoaderEntryOneShot not written before %s: the boot manager does not support it "
                 "(LoaderFeatures 0x%llx)\n", before, (unsigned long long)f);
        return;
    }
    st = gk3_bli_get(u"LoaderEntrySelected", sel, sizeof(sel));
    bool ascii = true;
    for (const char *c = sel; *c; c++)
        if (*c == '?')
            ascii = false;
    if (EFI_ERROR(st) || !sel[0] || !ascii) {
        gk3_logf("oneshot: LoaderEntryOneShot not written before %s: LoaderEntrySelected %s\n", before,
                 EFI_ERROR(st) ? gk3_efi_strerror(st) : !sel[0] ? "is empty" : "is not plain ASCII");
        return;
    }
    if (g_oneshot[0] && !str_cmp(g_oneshot, sel)) {
        /* 这次运行已经写过（还在验证的开机一开始就写了）：值还在就不再写，省一次 NV 写入 */
        static char cur[96];
        st = gk3_bli_get(u"LoaderEntryOneShot", cur, sizeof(cur));
        if (!EFI_ERROR(st) && !str_cmp(cur, sel)) {
            gk3_logf("oneshot: LoaderEntryOneShot=%s (LoaderEntrySelected) already written in this run, not written "
                     "again before %s\n", sel, before);
            return;
        }
    }
    gk3_memcpy(g_oneshot, sel, sizeof(g_oneshot));     /* 写之前就记下：SetVariable 生效、读回失败时值也可能已经写进去 */
    st = gk3_bli_set(u"LoaderEntryOneShot", sel);
    if (EFI_ERROR(st))
        anomaly("oneshot: writing LoaderEntryOneShot=%s before %s failed: %s; a reboot from there starts the boot "
                "manager's default entry", sel, before, gk3_efi_strerror(st));
    else
        gk3_logf("oneshot: LoaderEntryOneShot=%s (LoaderEntrySelected) written before %s (read back OK)\n", sel,
                 before);
}

/* 第一级扣了 tries 时已把 LoaderEntryOneShot 预置成 LoaderEntrySelected（gk3.s1tried=1）：值还是它就记进 g_oneshot，
 * 在 gk3boot 的菜单或 fail-open 菜单里关机时照样撤销，之后的 preset_oneshot 也不再重写。step_header 在检查其他选项
 * 之前调用：选项不合法而 fail-open 时也撤销得了 */
static void adopt_s1_oneshot(void)
{
    static char sel[96], cur[96];
    if (EFI_ERROR(gk3_bli_get(u"LoaderEntrySelected", sel, sizeof(sel))) || !sel[0] ||
        EFI_ERROR(gk3_bli_get(u"LoaderEntryOneShot", cur, sizeof(cur))) || str_cmp(cur, sel)) {
        gk3_logf("oneshot: the first stage decremented the tries but LoaderEntryOneShot is not LoaderEntrySelected\n");
        return;
    }
    gk3_memcpy(g_oneshot, sel, sizeof(g_oneshot));
    gk3_logf("oneshot: LoaderEntryOneShot=%s written by the first stage (the slot is still being verified)\n", sel);
}

/* 按选好的（ex.why：执行端；g_fox：第三方 recovery；g_recovery：boot_x 里的 recovery；否则 Android）交接。
 * 只有失败才回来 —— 那时 fail-open，换成新的原因。 */
static void __attribute__((noreturn)) boot_selected(void)
{
    gk3_bootimg *b = &boot.b;
    gk3_linux L = {
        .dtb_len = 0,
    };
    const char *stage = "?";
    if (ex.why) {
        /* 执行端：同一个 boot_x 的内核与 dtb，initrd 换成 fastboot.img */
        L.kernel = boot.img + b->kernel_off;
        L.kernel_len = b->kernel_size;
        L.initrd = ex.img;
        L.initrd_len = ex.len;
        L.dtb = boot.img + b->dtb_off;
        L.dtb_len = b->dtb_size;
        L.cmdline = ex.cmdline16;
        preset_oneshot("the executor");
        gk3_logf("gk3boot: booting the executor (why=%s) with boot_%c's kernel via LoadImage (t=%llu ms)\n", ex.why,
                 'a' + boot.slot, MS());
        EFI_STATUS r = gk3_linux_boot(&L, pre_start, &stage);
        /* BCB 可能已经清了；交接失败是入口内部错误 */
        fail_open("handoff", "executor %s: %s", stage, gk3_efi_strerror(r));
    }
    step_boot();
    /* 第三方 recovery：内核与 dtb 已经在这个 boot_x 里了，只把 initrd 换成 ESP 上那一份 */
    if (g_fox) {
        const char *fe = prepare_fox();
        if (fe)
            fail_open("fox", "%s", fe);
    }
    step_cmdline();
    L.kernel = boot.img + b->kernel_off;
    L.kernel_len = b->kernel_size;
    L.initrd = boot.img + b->ramdisk_off;
    L.initrd_len = b->ramdisk_size;
    L.dtb = boot.img + b->dtb_off;
    L.dtb_len = b->dtb_size;
    L.cmdline = g_cmdline16;
    if (g_fox) {
        L.initrd = fox.img;
        L.initrd_len = fox.len;
        preset_oneshot("the third-party recovery");
        gk3_logf("gk3boot: booting the third-party recovery from %s with boot_%c's kernel via LoadImage (t=%llu ms)\n",
                 opt.initrd, 'a' + boot.slot, MS());
    } else {
        if (g_recovery)
            preset_oneshot("the recovery");
        gk3_logf("gk3boot: booting boot_%c%s via LoadImage (t=%llu ms)\n", 'a' + g_slot, g_recovery ? " (recovery)" : "",
                 MS());
    }
    if (g_menu_drawn && !opt.observe)
        gk3_logo_draw("after the menu");      /* 菜单选定后清成了黑屏（README §5.10）；fail-open 菜单选定时已关掉屏幕输出 */
    EFI_STATUS r = gk3_linux_boot(&L, pre_start, &stage);
    /* 只有失败才回到这里 */
    fail_open("handoff", "%s: %s", stage, gk3_efi_strerror(r));
}

/* fail-open 菜单里选了"启动 Android"：重试 —— 预置 OneShot（README §5.7）后冷复位，外层再走一遍这个条目 */
static void __attribute__((noreturn)) retry_android(void)
{
    preset_oneshot("the retry");
    gk3_logf("fail-open: start Android again: ResetSystem(EfiResetCold) t=%llu ms\n", MS());
    gk3_log_close(&g_log);
    gk3_rt->ResetSystem(EfiResetCold, EFI_SUCCESS, 0, NULL);
    for (;;)
        gk3_bs->Stall(1000000);
}

/* fail-open 菜单（README §5.6 第 3、4 步）。gk3.menupick 给出且这是本次运行第一次要显示的菜单：不画，当作选了这一项，
 * 它当时不可用就按"关机"处理（不在测试里反复复位）。恢复模式、刷机模式、第三方 Recovery 不写 misc（不碰 BCB、不扣
 * tries、不计 boot_streak），再失败时回到 fail_open。没有 GOP：原因已在 ConOut 上，关掉看门狗、60 秒后关机。 */
static void __attribute__((noreturn)) failopen_menu(const char *why)
{
    gk3_menu_req rq = {0, opt.touchmap, opt.menudebug, why, false};
    for (;;) {
        gk3_pick p = GK3_PICK_POWEROFF;
        rq.items = menu_items();
        if (opt.menupick >= 0 && !g_pick_used) {
            g_pick_used = true;
            p = (rq.items & GK3_PICK_BIT(opt.menupick)) ? (gk3_pick)opt.menupick : GK3_PICK_POWEROFF;
            gk3_logf("fail-open: gk3.menupick=%s%s\n", gk3_pick_name((gk3_pick)opt.menupick),
                     p == (gk3_pick)opt.menupick ? "" : " (not available: power off)");
        } else {
            g_menu_drawn = true;
            gk3_menu_end e = gk3_menu_run(&rq, &p);
            if (e == GK3_MENU_NO_GOP) {
                /* 停掉 EC 的开机看门狗，否则它约 60 秒后先到，关机再开机，又回到这里（gk3ecwdt.h） */
                gk3_bs->SetWatchdogTimer(0, 0, 0, NULL);
                gk3_ec_wdt_stop();
                gk3_screenf("Android cannot be started. Powering off in 60 s\n");
                gk3_bs->Stall(60 * 1000 * 1000);
                power_off("fail-open without GOP");
            }
            if (e == GK3_MENU_IDLE)
                power_off("fail-open: no input for 300 s");
            gk3_bs->SetWatchdogTimer(WATCHDOG_SEC, WATCHDOG_CODE, 0, NULL);
            /* 选定之后到交接之前不再往屏幕上打字（交接前重画 Logo）；再失败时 fail_open 重新打开。观察模式照旧
             * 上屏幕 */
            if (!opt.observe)
                gk3_lg.screen = false;
            gk3_logf("fail-open: picked %s\n", gk3_pick_name(p));
        }
        switch (p) {
        case GK3_PICK_ANDROID:
            retry_android();
        case GK3_PICK_RECOVERY:
            executor_drop();
            g_fox = false;
            g_recovery = true;
            g_event = "menu-recovery";
            boot_selected();
        case GK3_PICK_FOX:
            executor_drop();
            use_fox();
            boot_selected();
        case GK3_PICK_FASTBOOT: {
            const char *xe;
            g_fox = g_recovery = false;
            if ((xe = prepare_executor("fastboot", g_slot)) != NULL)
                fail_open("executor", "%s", xe);
            boot_selected();
        }
        case GK3_PICK_OTHER:
            other_systems(false);              /* 成功就不回来 */
            rq.var_failed = true;
            break;
        case GK3_PICK_POWEROFF:
        default:
            power_off("fail-open: power off");
        }
    }
}

/* 开机菜单的触发（README §5.5）：读键、计时、延时给 libgk3core 的 gk3_keys_menu */
static unsigned keys_read(void *ctx, unsigned which)
{
    (void)ctx;
    return gk3_keys_read(which);
}
static uint64_t keys_now(void *ctx)
{
    uint64_t hz = gk3_tick_hz();
    (void)ctx;
    return hz >= 1000 ? gk3_ticks() / (hz / 1000) : 0;
}
static void keys_sleep(void *ctx, unsigned ms)
{
    (void)ctx;
    gk3_bs->Stall((UINTN)ms * 1000);
}

/* 只在动作模式的正常入口上弹菜单（观察模式、第三方 recovery、gk3.action 条目都是专用入口）；gk3.menupick 给出时直接
 * 视为触发。电源键没按着时只读一次电源键、不等待。 */
static bool menu_wanted(void)
{
    gk3_keys_io io = {keys_read, keys_now, keys_sleep, NULL};
    gk3_keys_out o;
    if (opt.observe || g_fox || opt.action[0])
        return false;
    if (opt.menupick >= 0) {
        gk3_logf("menu: gk3.menupick=%s given -> menu\n", gk3_pick_name((gk3_pick)opt.menupick));
        return true;
    }
    bool m = gk3_keys_menu(&io, &o);
    gk3_logf("menu: keys power=%u up=%u down=%u -> %s (waited %u ms)\n", o.power, o.up, o.down, m ? "menu" : "boot",
             o.waited_ms);
    return m;
}

/* ------------------------------------------------------------------ main */

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    gk3efi_init(image, st);
    T0 = gk3_ticks();
    gk3_log_init(LOG_CAP);
    gk3_lg.screen = false;      /* 模式定下来之前先不上屏幕（动作模式整个正常路径都不上） */
    step_header();
    if (!opt.observe)           /* 观察模式在屏幕上打诊断文字，不画 */
        gk3_logo_draw("at start");  /* 外层的菜单或文字换回固件的开机 Logo，一直留到 Android 的开机动画 */
    g_menu = menu_wanted();     /* step_header 之后、step_serial 之前 */
    step_serial();
    step_disk();
    step_misc();
    boot_selected();
    return EFI_SUCCESS;         /* 不可达 */
}
