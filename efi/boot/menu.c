/* gk3boot 的启动菜单，见 menu.h。画面用 GOP Blt 自己画（字形来自 GNU Unifont，构建时由 mkfont.py 只挑用到的字），
 * 输入是 ConIn 的按键（音量键移动、电源键 / 回车确认）加固件的触摸（AbsolutePointer，点哪项选哪项）。 */
#include "menu.h"

typedef struct {
    uint32_t cp;
    uint8_t wide;              /* 0 = 8×16，1 = 16×16 */
    uint8_t rows[32];
} gk3_glyph;
#include "font_gen.h"

/* —— 菜单文字（mkfont.py 从这里的字符串里挑字形）—— */
static const char *const kLabel[GK3_PICK_COUNT][2] = {
    [GK3_PICK_ANDROID] = {"启动 Android", "Start Android"},
    [GK3_PICK_RECOVERY] = {"恢复模式", "Recovery"},
    [GK3_PICK_FASTBOOT] = {"刷机模式", "Fastboot"},
    [GK3_PICK_WINDOWS] = {"启动 Windows", "Start Windows"},
    [GK3_PICK_SDBOOT] = {"更多启动项", "More boot options"},
    [GK3_PICK_POWEROFF] = {"关机", "Power off"},
};
static const char kTitle[] = "启动菜单";
static const char kTitleEn[] = "Boot menu";
static const char kHint[] = "音量键选择，电源键确认，也可以直接点选";
static const char kHintEn[] = "Volume keys to move, power key to select, or tap an option";

const char *gk3_pick_name(gk3_pick p)
{
    static const char *const n[GK3_PICK_COUNT] = {"android", "recovery", "fastboot", "windows", "sdboot", "poweroff"};
    return (unsigned)p < GK3_PICK_COUNT ? n[p] : "?";
}

/* ------------------------------------------------------------------ 音量键电平
 *
 * 照固件 ButtonsDxe（BIOS 2.16，5bd181db-…）的读法：它的状态快照函数（RVA 0x3c50）用 PMIC PwrOn 协议第 0x18 号
 * 函数读 RESIN（参数 0, 1），用 PmicGpio 协议第 0x38 号函数读另一个音量键（参数 1, 5, 0，值 != 1 算按下）。
 * 12-09 用 gk3probe.pon 上机核对过：两个键各自、同时按住都读得对，一次约 13 µs。 */
static const EFI_GUID guid_pmic_pwron = {0x9ba45b66, 0xefa4, 0x441c, {0xa3, 0xe4, 0xed, 0x22, 0x24, 0x78, 0x6b, 0xe2}};
static const EFI_GUID guid_pmic_gpio = {0x4bc5c6d7, 0x4ca4, 0x8835, {0xd1, 0xbc, 0xd2, 0x9c, 0xc2, 0x02, 0x5d, 0x4a}};
typedef EFI_STATUS (EFIAPI *pon_rt_fn)(UINT32 pmic, UINT32 irq, BOOLEAN *on);
typedef EFI_STATUS (EFIAPI *gpio_rd_fn)(UINT32 pmic, UINT32 gpio, UINT32 kind, UINT8 *val);

bool gk3_menu_held(void)
{
    uint8_t *pwron = NULL, *gpio = NULL;
    BOOLEAN resin = 0;
    UINT8 level = 1;
    if (!EFI_ERROR(gk3_bs->LocateProtocol((EFI_GUID *)&guid_pmic_pwron, NULL, (void **)&pwron)) && pwron)
        (*(pon_rt_fn *)(pwron + 0x18))(0, 1, &resin);
    if (!EFI_ERROR(gk3_bs->LocateProtocol((EFI_GUID *)&guid_pmic_gpio, NULL, (void **)&gpio)) && gpio)
        (*(gpio_rd_fn *)(gpio + 0x38))(1, 5, 0, &level);
    return resin || level != 1;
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
        gk3_logf("menu: touch start: %s\n", gk3_efi_strerror(st));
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
        gk3_logf("menu: touch x %llu..%llu y %llu..%llu\n", (unsigned long long)ap->mode->min_x,
                 (unsigned long long)ap->mode->max_x, (unsigned long long)ap->mode->min_y,
                 (unsigned long long)ap->mode->max_y);
    else
        gk3_logf("menu: no touch AbsolutePointer\n");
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

/* —— 布局：标题、提示，下面一列等宽的按钮 —— */
static gk3_pick g_item[GK3_PICK_COUNT];
static unsigned g_n;

static unsigned row_x(void) { return W / 5; }
static unsigned row_w(void) { return W - 2 * row_x(); }
static unsigned row_h(void) { return 9 * U; }
static unsigned row_y(unsigned i) { return 26 * U + i * 11 * U; }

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
    fill(0, 0, W, H, C_BG);
    unsigned tw = text_w(kTitle, 4) + 3 * U + text_w(kTitleEn, 3), tx = (W - tw) / 2;
    text(tx, 6 * U, kTitle, 4, C_TEXT, C_BG);
    text(tx + text_w(kTitle, 4) + 3 * U, 6 * U + 16, kTitleEn, 3, C_DIM, C_BG);
    text_center(14 * U, kHint, 2, C_DIM);
    text_center(14 * U + 44, kHintEn, 2, C_DIM);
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

gk3_pick gk3_menu_run(unsigned items, unsigned map, bool debug)
{
    if (EFI_ERROR(gk3_bs->LocateProtocol((EFI_GUID *)&gk3_guid_gop, NULL, (void **)&g_gop)) || !g_gop ||
        !g_gop->Mode || !g_gop->Mode->Info) {
        gk3_logf("menu: no GOP, booting Android\n");
        return GK3_PICK_ANDROID;
    }
    W = g_gop->Mode->Info->HorizontalResolution;
    H = g_gop->Mode->Info->VerticalResolution;
    U = H / 100;
    g_n = 0;
    for (unsigned p = 0; p < GK3_PICK_COUNT; p++)
        if (items & GK3_PICK_BIT(p))
            g_item[g_n++] = (gk3_pick)p;
    unsigned sel = 0;
    draw_all(sel);
    /* 唤起菜单时按着的那个音量键可能已经在 ConIn 里排了一个按下事件，别让它挪走选中项 */
    gk3_st->ConIn->Reset(gk3_st->ConIn, FALSE);
    abs_pointer *ap = touch_open();
    abs_state last = {0};
    int pressed = -1;
    for (;;) {
        EFI_INPUT_KEY k;
        int pick = -1;
        if (gk3_st->ConIn->ReadKeyStroke(gk3_st->ConIn, &k) == EFI_SUCCESS) {
            unsigned to = sel;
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
            bool down = s.buttons & 1, on = touch_map(ap->mode, &s, map, &sx, &sy);
            int r = on ? row_at(sx, sy) : -1;
            if (debug) {
                char b[96];
                gk3_snprintf(b, sizeof(b), "touch raw %llu,%llu btn 0x%x -> %u,%u  map %u      ",
                             (unsigned long long)s.x, (unsigned long long)s.y, s.buttons, sx, sy, map);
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
            gk3_logf("menu: picked %s\n", gk3_pick_name(g_item[pick]));
            return g_item[pick];
        }
        gk3_bs->Stall(10000);
    }
}
