/* gk3boot 的启动菜单，见 menu.h。画面用 GOP Blt 自己画（字形来自 GNU Unifont，构建时由 mkfont.py 只挑用到的字：
 * 菜单上显示的中文都要写在本文件的字符串里），输入是 ConIn 的按键（音量键移动、电源键 / 回车确认）加固件的触摸
 * （AbsolutePointer，点哪项选哪项）。 */
#include "menu.h"

#include "gk3ecwdt.h"
#include "gk3keys.h"

typedef struct {
    uint32_t cp;
    uint8_t wide;              /* 0 = 8×16，1 = 16×16 */
    uint8_t rows[32];
} gk3_glyph;
#include "font_gen.h"

/* —— 菜单文字（mkfont.py 从这里的字符串里挑字形；规格 8.3、8.5、8.6 的建议文字，待用户上机确认）—— */
static const char *const kLabel[GK3_PICK_COUNT][2] = {
    [GK3_PICK_ANDROID] = {"启动 Android", "Start Android"},
    [GK3_PICK_RECOVERY] = {"恢复模式", "Recovery"},
    [GK3_PICK_FASTBOOT] = {"刷机模式", "Fastboot"},
    [GK3_PICK_FOX] = {"第三方 Recovery", "Third-party recovery"},
    [GK3_PICK_OTHER] = {"其他系统", "Other systems"},
    [GK3_PICK_POWEROFF] = {"关机", "Power off"},
};
static const char kTitle[] = "启动菜单";
static const char kTitleEn[] = "Boot menu";
static const char kFailTitle[] = "无法启动 Android";
static const char kFailTitleEn[] = "Android cannot be started";
static const char kHint[] = "音量键选择，电源键确认，也可以直接点选";
static const char kHintEn[] = "Volume keys to move, power key to select, or tap an option";
static const char kVarFail[] = "无法设置启动管理器变量";
static const char kVarFailEn[] = "Cannot set the boot manager variable";

const char *gk3_pick_name(gk3_pick p)
{
    static const char *const n[GK3_PICK_COUNT] = {"android", "recovery", "fastboot", "fox", "other", "poweroff"};
    return (unsigned)p < GK3_PICK_COUNT ? n[p] : "?";
}

/* ------------------------------------------------------------------ 触摸
 *
 * 结构体按 UEFI 规范 12.7 自己声明。BIOS 2.16 的 I2cTouchPanel 只装 AbsolutePointer、不碰硬件，要先调华为的启动协议
 * （打开 I2C、起 40 ms 轮询，约 0.6 s），再调 config_gpio 把 GPIO 174 拉低，否则只收得到一份报告
 * （efi/probe/gk3probe.c 的 step_touch 上方有来历）。开机正常路径不做这些，只在菜单弹出后做。 */
typedef struct {
    UINT64 min_x, min_y, min_z, max_x, max_y, max_z;
    UINT32 attributes;
} abs_mode;
typedef struct {
    UINT64 x, y, z;
    UINT32 buttons;
} abs_state;
typedef struct abs_pointer {
    EFI_STATUS (EFIAPI *reset)(struct abs_pointer *, BOOLEAN);
    EFI_STATUS (EFIAPI *get_state)(struct abs_pointer *, abs_state *);
    EFI_EVENT wait;
    abs_mode *mode;
} abs_pointer;

static const EFI_GUID guid_hw_touch_init = {0x8d59d323, 0xc654, 0x4ae7, {0x7b, 0x15, 0xf2, 0x59, 0x04, 0x99, 0x2a, 0x42}};
typedef struct hw_touch_init {
    UINT64 started;
    EFI_STATUS (EFIAPI *start)(struct hw_touch_init *);
    void (EFIAPI *config_gpio)(void);
} hw_touch_init;

/* 触摸屏自己的那个 AbsolutePointer（ConsoleIn 句柄上的是 ConSplitter 的聚合，坐标被换算成 0..65535） */
static abs_pointer *touch_open(void)
{
    hw_touch_init *hw = NULL;
    if (!EFI_ERROR(gk3_bs->LocateProtocol((EFI_GUID *)&guid_hw_touch_init, NULL, (void **)&hw)) && hw &&
        !(hw->started & 0xff)) {
        EFI_STATUS st = hw->start(hw);
        hw->config_gpio();
        gk3_logd("menu: touch start: %s\n", gk3_efi_strerror(st));
    }
    UINTN n = 0;
    EFI_HANDLE *hs = NULL;
    abs_pointer *ap = NULL;
    gk3_handles(&gk3_guid_abs_pointer, &n, &hs);
    for (UINTN i = 0; i < n && !ap; i++) {
        abs_pointer *p = NULL;
        if (hs[i] != gk3_st->ConsoleInHandle &&
            !EFI_ERROR(gk3_bs->HandleProtocol(hs[i], (EFI_GUID *)&gk3_guid_abs_pointer, (void **)&p)) && p &&
            p->mode && p->mode->max_x > p->mode->min_x && p->mode->max_y > p->mode->min_y)
            ap = p;
    }
    gk3_free(hs);
    if (ap)
        gk3_logd("menu: touch x %llu..%llu y %llu..%llu\n", (unsigned long long)ap->mode->min_x,
                 (unsigned long long)ap->mode->max_x, (unsigned long long)ap->mode->min_y,
                 (unsigned long long)ap->mode->max_y);
    else
        gk3_logd("menu: no touch AbsolutePointer\n");
    return ap;
}

/* ------------------------------------------------------------------ 画面 */

static EFI_GRAPHICS_OUTPUT_PROTOCOL *g_gop;
static unsigned W, H, U;       /* 屏幕宽高；U = H / 100，布局的单位 */

#define C_BG 0x101317
#define C_ROW 0x262b33
#define C_SEL 0x2f6fde
#define C_TEXT 0xffffff
#define C_DIM 0xa0a8b4
#define C_WARN 0xffb020

static EFI_GRAPHICS_OUTPUT_BLT_PIXEL px(uint32_t rgb)
{
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL p = {(UINT8)rgb, (UINT8)(rgb >> 8), (UINT8)(rgb >> 16), 0};
    return p;
}

static void fill(unsigned x, unsigned y, unsigned w, unsigned h, uint32_t rgb)
{
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL p = px(rgb);
    g_gop->Blt(g_gop, &p, EfiBltVideoFill, 0, 0, x, y, w, h, 0);
}

/* UTF-8 → 码点；*s 前进 */
static uint32_t utf8_next(const char **s)
{
    const uint8_t *p = (const uint8_t *)*s;
    uint32_t c = *p++;
    if (c >= 0xf0)
        c = (c & 0x07) << 18 | (p[0] & 0x3fu) << 12 | (p[1] & 0x3fu) << 6 | (p[2] & 0x3fu), p += 3;
    else if (c >= 0xe0)
        c = (c & 0x0f) << 12 | (p[0] & 0x3fu) << 6 | (p[1] & 0x3fu), p += 2;
    else if (c >= 0xc0)
        c = (c & 0x1f) << 6 | (p[0] & 0x3fu), p += 1;
    *s = (const char *)p;
    return c;
}

static const gk3_glyph *glyph(uint32_t cp)
{
    size_t lo = 0, hi = sizeof(gk3_font) / sizeof(gk3_font[0]);
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (gk3_font[mid].cp < cp)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < sizeof(gk3_font) / sizeof(gk3_font[0]) && gk3_font[lo].cp == cp ? &gk3_font[lo] : glyph('?');
}

static unsigned text_w(const char *s, unsigned scale)
{
    unsigned w = 0;
    while (*s)
        w += (glyph(utf8_next(&s))->wide ? 16 : 8) * scale;
    return w;
}

/* 在 (x, y) 画一行字，高 16×scale；先在内存里画好整行再一次 Blt */
static void text(unsigned x, unsigned y, const char *s, unsigned scale, uint32_t fg, uint32_t bg)
{
    unsigned w = text_w(s, scale), h = 16 * scale;
    if (!w || x + w > W || y + h > H)
        return;
    EFI_GRAPHICS_OUTPUT_BLT_PIXEL *buf = gk3_alloc((size_t)w * h * sizeof(*buf)), f = px(fg), b = px(bg);
    if (!buf)
        return;
    for (size_t i = 0; i < (size_t)w * h; i++)
        buf[i] = b;
    unsigned cx = 0;
    while (*s) {
        const gk3_glyph *g = glyph(utf8_next(&s));
        unsigned gw = g->wide ? 16 : 8;
        for (unsigned r = 0; r < 16; r++) {
            unsigned bits = g->wide ? (unsigned)g->rows[2 * r] << 8 | g->rows[2 * r + 1] : g->rows[r];
            for (unsigned c = 0; c < gw; c++) {
                if (!(bits >> (gw - 1 - c) & 1))
                    continue;
                for (unsigned dy = 0; dy < scale; dy++)
                    for (unsigned dx = 0; dx < scale; dx++)
                        buf[(size_t)(r * scale + dy) * w + cx + c * scale + dx] = f;
            }
        }
        cx += gw * scale;
    }
    g_gop->Blt(g_gop, buf, EfiBltBufferToVideo, 0, 0, x, y, w, h, 0);
    gk3_free(buf);
}

static void text_center(unsigned y, const char *s, unsigned scale, uint32_t fg)
{
    unsigned w = text_w(s, scale);
    text(w < W ? (W - w) / 2 : 0, y, s, scale, fg, C_BG);
}

/* —— 布局：标题、提示（或 fail-open 的原因、写变量失败的提示），下面一列等宽的按钮 —— */
static gk3_pick g_item[GK3_PICK_COUNT];
static unsigned g_n;
static const gk3_menu_req *g_req;
static unsigned g_top;             /* 第一行按钮的 y：文字多时往下挪 */

#define REASON_LINES 4
#define REASON_COLS 160
static char g_reason[REASON_LINES][REASON_COLS + 4];
static unsigned g_nreason;

static unsigned row_x(void) { return W / 5; }
static unsigned row_w(void) { return W - 2 * row_x(); }
static unsigned row_h(void) { return 9 * U; }
static unsigned row_y(unsigned i) { return g_top + i * 11 * U; }

/* 原因按屏宽折行（scale 2 的半角字 16 点宽，左右各留 4U），尽量在空格处断，最多 REASON_LINES 行，放不下的末尾加 "..." */
static void wrap_reason(const char *s)
{
    unsigned cols = W > 8 * U + 16 * 8 ? (W - 8 * U) / 16 : 8;
    if (cols > REASON_COLS)
        cols = REASON_COLS;
    g_nreason = 0;
    while (*s && g_nreason < REASON_LINES) {
        size_t n = gk3_strlen(s), take = n > cols ? cols : n;
        if (n > cols)
            for (size_t k = cols; k > cols / 2; k--)
                if (s[k] == ' ') {
                    take = k;
                    break;
                }
        char *o = g_reason[g_nreason++];
        for (size_t k = 0; k < take; k++)
            o[k] = (s[k] >= 0x20 && s[k] < 0x7f) ? s[k] : '?';
        o[take] = 0;
        s += take;
        while (*s == ' ')
            s++;
        if (*s && g_nreason == REASON_LINES) {     /* 还有放不下的：最后一行以 "..." 结尾 */
            size_t k = take + 3 <= cols ? take : cols - 3;
            o[k] = '.', o[k + 1] = '.', o[k + 2] = '.', o[k + 3] = 0;
        }
    }
}

static void draw_row(unsigned i, bool sel)
{
    uint32_t bg = sel ? C_SEL : C_ROW;
    unsigned x = row_x(), y = row_y(i), w = row_w(), h = row_h();
    const char *zh = kLabel[g_item[i]][0], *en = kLabel[g_item[i]][1];
    fill(x, y, w, h, bg);
    text(x + 4 * U, y + (h - 48) / 2, zh, 3, C_TEXT, bg);
    text(x + w - 4 * U - text_w(en, 2), y + (h - 32) / 2, en, 2, sel ? C_TEXT : C_DIM, bg);
}

static void draw_all(unsigned sel)
{
    const char *t = g_req->reason ? kFailTitle : kTitle, *te = g_req->reason ? kFailTitleEn : kTitleEn;
    unsigned y = 14 * U;
    fill(0, 0, W, H, C_BG);
    unsigned tw = text_w(t, 4) + 3 * U + text_w(te, 3), tx = tw < W ? (W - tw) / 2 : 0;
    text(tx, 6 * U, t, 4, C_TEXT, C_BG);
    text(tx + text_w(t, 4) + 3 * U, 6 * U + 16, te, 3, C_DIM, C_BG);
    if (g_req->var_failed) {
        text_center(y, kVarFail, 2, C_WARN);
        text_center(y + 44, kVarFailEn, 2, C_WARN);
        y += 88;
    }
    if (g_req->reason) {
        for (unsigned i = 0; i < g_nreason; i++, y += 36)
            text(4 * U, y, g_reason[i], 2, C_WARN, C_BG);
    } else if (!g_req->var_failed) {
        text_center(y, kHint, 2, C_DIM);
        text_center(y + 44, kHintEn, 2, C_DIM);
        y += 88;
    }
    g_top = y + 2 * U > 26 * U ? y + 2 * U : 26 * U;
    for (unsigned i = 0; i < g_n; i++)
        draw_row(i, i == sel);
}

static int row_at(unsigned sx, unsigned sy)
{
    for (unsigned i = 0; i < g_n; i++)
        if (sx >= row_x() && sx < row_x() + row_w() && sy >= row_y(i) && sy < row_y(i) + row_h())
            return (int)i;
    return -1;
}

static bool touch_map(const abs_mode *m, const abs_state *s, unsigned map, unsigned *sx, unsigned *sy)
{
    uint64_t x = s->x - m->min_x, xs = m->max_x - m->min_x, y = s->y - m->min_y, ys = m->max_y - m->min_y;
    if (map & 1) {
        uint64_t t = x;
        x = y, y = t, t = xs, xs = ys, ys = t;
    }
    if (x > xs || y > ys)
        return false;
    *sx = (unsigned)(x * (W - 1) / xs);
    *sy = (unsigned)(y * (H - 1) / ys);
    if (map & 2)
        *sx = W - 1 - *sx;
    if (map & 4)
        *sy = H - 1 - *sy;
    return true;
}

#define SCAN_POWER 0x0102      /* 本机电源键短按（ButtonsDxe 报的是 SCAN_SUSPEND） */

/* 菜单画出之后（含 touch_open）只用 gk3_logd 记日志：fail-open 时 gk3_lg.screen 为真，gk3_logf 会经 ConOut 把文字
 * 画在菜单上；光标在最后一行时换行还会让 GraphicsConsole 整屏上滚，菜单的图像随之上移，而触摸仍按 row_at 的原坐标
 * 判定，可能选中相邻的项。这些行照样进内存缓冲，调用方写 ESP 日志时一并写入。 */
gk3_menu_end gk3_menu_run(const gk3_menu_req *req, gk3_pick *out)
{
    if (EFI_ERROR(gk3_bs->LocateProtocol((EFI_GUID *)&gk3_guid_gop, NULL, (void **)&g_gop)) || !g_gop ||
        !g_gop->Mode || !g_gop->Mode->Info) {
        gk3_logf("menu: no GOP\n");
        return GK3_MENU_NO_GOP;
    }
    W = g_gop->Mode->Info->HorizontalResolution;
    H = g_gop->Mode->Info->VerticalResolution;
    U = H / 100;
    g_req = req;
    g_n = 0;
    for (unsigned p = 0; p < GK3_PICK_COUNT; p++)
        if (req->items & GK3_PICK_BIT(p))
            g_item[g_n++] = (gk3_pick)p;
    if (!g_n)
        g_item[g_n++] = GK3_PICK_POWEROFF;
    if (req->reason)
        wrap_reason(req->reason);
    unsigned sel = 0;
    /* 1. 画出菜单，关掉看门狗与 EC 的开机看门狗（等人选，多久都行）。两种菜单都是等人处理的状态：按键调出的菜单本身
     *    就是用户操作；fail-open 菜单没人操作时由第 7 步的 300 秒关机收尾，不停的话约 60 秒后 EC 送来的电源键会被当作
     *    确认，选中"启动 Android"冷复位重试，形成无人值守的重启循环（gk3ecwdt.h） */
    draw_all(sel);
    gk3_bs->SetWatchdogTimer(0, 0, 0, NULL);
    gk3_ec_wdt_stop();
    /* 2. 启动触摸（约 0.6 s，与下面等按键松开重叠） */
    abs_pointer *ap = touch_open();
    /* 3. 等三个键都松开：调出菜单时按着的键不能直接当作确认。最多 10 秒，之后照样继续（按住不放的键不会再产生按下事件） */
    unsigned held = 0, i;
    for (i = 0; i < 1000 && (held = gk3_keys_read(GK3_KEY_POWER | GK3_KEY_UP | GK3_KEY_DOWN)) != 0; i++)
        gk3_bs->Stall(10000);
    gk3_logd("menu: keys released after %u ms%s\n", i * 10, held ? " (still held at 10 s, continuing)" : "");
    /* 4. 清空 ConIn：按着键时排进来的按下事件不算 */
    EFI_INPUT_KEY k;
    while (gk3_st->ConIn->ReadKeyStroke(gk3_st->ConIn, &k) == EFI_SUCCESS)
        ;
    gk3_st->ConIn->Reset(gk3_st->ConIn, FALSE);
    /* 5. 触摸的基准：之前按着的触点不算点击 */
    abs_state last = {0};
    if (ap && ap->get_state(ap, &last) != EFI_SUCCESS)
        gk3_memset(&last, 0, sizeof(last));
    int pressed = -1;
    /* 6. 接受输入；7. 从这里起计无输入时间，GK3_MENU_IDLE_SEC 秒没有按键或触摸就清屏返回（调用方关机） */
    uint64_t idle0 = gk3_ticks();
    for (;;) {
        int pick = -1;
        if (gk3_st->ConIn->ReadKeyStroke(gk3_st->ConIn, &k) == EFI_SUCCESS) {
            unsigned to = sel;
            idle0 = gk3_ticks();
            if (k.ScanCode == SCAN_UP)
                to = (sel + g_n - 1) % g_n;
            else if (k.ScanCode == SCAN_DOWN)
                to = (sel + 1) % g_n;
            else if (k.ScanCode == SCAN_POWER || k.UnicodeChar == CHAR_CARRIAGE_RETURN || k.UnicodeChar == ' ')
                pick = (int)sel;
            if (to != sel) {
                draw_row(sel, false);
                draw_row(to, true);
                sel = to;
            }
        }
        abs_state s;
        if (ap && ap->get_state(ap, &s) == EFI_SUCCESS &&
            (s.x != last.x || s.y != last.y || s.buttons != last.buttons)) {
            unsigned sx = 0, sy = 0;
            bool down = s.buttons & 1, on = touch_map(ap->mode, &s, req->touch_map, &sx, &sy);
            int r = on ? row_at(sx, sy) : -1;
            idle0 = gk3_ticks();
            if (req->debug) {
                char b[96];
                gk3_snprintf(b, sizeof(b), "touch raw %llu,%llu btn 0x%x -> %u,%u  map %u      ",
                             (unsigned long long)s.x, (unsigned long long)s.y, s.buttons, sx, sy, req->touch_map);
                text(2 * U, H - 5 * U, b, 2, C_DIM, C_BG);
            }
            if (down) {
                pressed = r;
                if (r >= 0 && (unsigned)r != sel) {
                    draw_row(sel, false);
                    draw_row((unsigned)r, true);
                    sel = (unsigned)r;
                }
            } else if (last.buttons & 1) {
                /* 抬起：抬起时的坐标不可靠，用按下时落在的那一项 */
                if (pressed >= 0)
                    pick = pressed;
                pressed = -1;
            }
            last = s;
        }
        if (pick >= 0) {
            fill(0, 0, W, H, 0);
            gk3_logd("menu: picked %s\n", gk3_pick_name(g_item[pick]));
            *out = g_item[pick];
            return GK3_MENU_PICKED;
        }
        if (gk3_us_since(idle0) >= (uint64_t)GK3_MENU_IDLE_SEC * 1000000u) {
            fill(0, 0, W, H, 0);
            gk3_logd("menu: no input for %u s\n", GK3_MENU_IDLE_SEC);
            return GK3_MENU_IDLE;
        }
        gk3_bs->Stall(10000);
    }
}
