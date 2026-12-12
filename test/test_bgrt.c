/* 开机Logo：BGRT的查找（表都是手工拼的，布局同UEFI固件）与BMP解码。 */
#include "t.h"

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}

/* 把off处的校验和字节改成让前n字节之和为0 */
static void fix_sum(uint8_t *p, size_t n, size_t off)
{
    uint8_t s = 0;
    p[off] = 0;
    for (size_t i = 0; i < n; i++)
        s = (uint8_t)(s + p[i]);
    p[off] = (uint8_t)(0x100 - s);
}

static void header(uint8_t *t, const char *sig, uint32_t len)
{
    memset(t, 0, 36);
    memcpy(t, sig, 4);
    put32(t + 4, len);
    t[8] = 1;
    memcpy(t + 10, "GK3TST", 6);
}

static uint8_t rsdp[36], xsdt[36 + 4 * 8], facp[36], bgrt[56], bgrt2[56], bmp[54 + 2 * 12];

/* 合格的一套：XSDT列FACP、一个空项、BGRT；BMP是3×2、24位（每行9字节补到12） */
static void build(void)
{
    memset(rsdp, 0, sizeof(rsdp));
    memcpy(rsdp, "RSD PTR ", 8);
    rsdp[15] = 2;
    put32(rsdp + 20, sizeof(rsdp));
    put64(rsdp + 24, (uint64_t)(uintptr_t)xsdt);
    fix_sum(rsdp, 20, 8);
    fix_sum(rsdp, sizeof(rsdp), 32);

    header(facp, "FACP", sizeof(facp));
    fix_sum(facp, sizeof(facp), 9);

    memset(bmp, 0, sizeof(bmp));
    bmp[0] = 'B';
    bmp[1] = 'M';
    put32(bmp + 2, sizeof(bmp));
    put32(bmp + 10, 54);
    put32(bmp + 14, 40);
    put32(bmp + 18, 3);
    put32(bmp + 22, 2);
    put16(bmp + 26, 1);
    put16(bmp + 28, 24);

    header(bgrt, "BGRT", sizeof(bgrt));
    put16(bgrt + 36, 1);
    bgrt[38] = 0x01;            /* 已显示、没有旋转 */
    bgrt[39] = 0;               /* BMP */
    put64(bgrt + 40, (uint64_t)(uintptr_t)bmp);
    put32(bgrt + 48, 896);
    put32(bgrt + 52, 639);
    fix_sum(bgrt, sizeof(bgrt), 9);

    header(xsdt, "XSDT", 36 + 3 * 8);
    put64(xsdt + 36, (uint64_t)(uintptr_t)facp);
    put64(xsdt + 44, 0);
    put64(xsdt + 52, (uint64_t)(uintptr_t)bgrt);
    fix_sum(xsdt, 36 + 3 * 8, 9);
}

/* MateBook E Go的布局：先列平台静态表里的一张（那里status为7，标着旋转），最后才是开机Logo驱动装的那一张。
 * 这里第一张是第二张的拷贝，带自己的status与位置(1,2) */
static void build_two(uint8_t status)
{
    build();
    memcpy(bgrt2, bgrt, sizeof(bgrt2));
    bgrt2[38] = status;
    put32(bgrt2 + 48, 1);
    put32(bgrt2 + 52, 2);
    fix_sum(bgrt2, sizeof(bgrt2), 9);
    header(xsdt, "XSDT", sizeof(xsdt));
    put64(xsdt + 36, (uint64_t)(uintptr_t)facp);
    put64(xsdt + 44, (uint64_t)(uintptr_t)bgrt2);
    put64(xsdt + 52, 0);
    put64(xsdt + 60, (uint64_t)(uintptr_t)bgrt);
    fix_sum(xsdt, sizeof(xsdt), 9);
}

static gk3_err find(gk3_bgrt *b)
{
    return gk3_bgrt_find(rsdp, b);
}

static void test_find(void)
{
    gk3_bgrt b;

    build();
    CHECK_EQ(find(&b), GK3_OK);
    CHECK(b.bmp == bmp && b.bmp_len == sizeof(bmp) && b.x == 896 && b.y == 639, "图片、大小与位置取自表");
    CHECK(b.count == 1 && b.index == 1, "一张BGRT，用第一张：count=%u index=%u", b.count, b.index);

    build_two(0x07);
    CHECK(find(&b) == GK3_OK && b.x == 896 && b.y == 639 && b.count == 2 && b.index == 2,
          "两张，第一张标着旋转：用第二张");
    build_two(0x01);
    CHECK(find(&b) == GK3_OK && b.x == 896 && b.index == 2, "两张都合格：用最后一张");
    build_two(0x01);
    bgrt2[9]++;
    CHECK(find(&b) == GK3_OK && b.index == 2, "第一张校验和不对：跳过");
    build_two(0x01);
    put64(bgrt + 40, 0);
    fix_sum(bgrt, sizeof(bgrt), 9);
    CHECK(find(&b) == GK3_OK && b.x == 1 && b.y == 2 && b.index == 1, "最后一张没有图片：用第一张");
    build_two(0x07);
    put64(bgrt + 40, 0);
    fix_sum(bgrt, sizeof(bgrt), 9);
    CHECK(find(&b) == GK3_EMAGIC && b.count == 2 && b.index == 0 && !b.bmp, "都不合格：最后一张的原因");

    CHECK_EQ(gk3_bgrt_find(NULL, &b), GK3_ENOENT);
    build();
    rsdp[3] = 'X';
    CHECK_EQ(find(&b), GK3_EMAGIC);
    build();
    rsdp[15] = 0;
    fix_sum(rsdp, 20, 8);
    fix_sum(rsdp, sizeof(rsdp), 32);
    CHECK_EQ(find(&b), GK3_ENOENT);             /* ACPI 1.0：没有XSDT */
    build();
    rsdp[32]++;
    CHECK_EQ(find(&b), GK3_ECRC);
    build();
    put64(rsdp + 24, 0);
    fix_sum(rsdp, sizeof(rsdp), 32);
    CHECK_EQ(find(&b), GK3_ENOENT);

    build();
    xsdt[9]++;
    CHECK_EQ(find(&b), GK3_ECRC);
    build();
    put32(xsdt + 4, 36 + 3 * 8 - 4);
    fix_sum(xsdt, 36 + 3 * 8 - 4, 9);
    CHECK_EQ(find(&b), GK3_ERANGE);             /* 长度不是整数个表项 */
    build();
    put32(xsdt + 4, 44);
    fix_sum(xsdt, 44, 9);
    CHECK(find(&b) == GK3_ENOENT && b.count == 0, "XSDT里没有BGRT");

    build();
    bgrt[9]++;
    CHECK_EQ(find(&b), GK3_ECRC);
    build();
    put16(bgrt + 36, 2);
    fix_sum(bgrt, sizeof(bgrt), 9);
    CHECK_EQ(find(&b), GK3_EVERSION);
    build();
    put32(bgrt + 4, 52);
    fix_sum(bgrt, 52, 9);
    CHECK_EQ(find(&b), GK3_ERANGE);
    build();
    bgrt[38] = 0x03;
    fix_sum(bgrt, sizeof(bgrt), 9);
    CHECK_EQ(find(&b), GK3_EINVAL);             /* 旋转90度 */
    build();
    bgrt[38] = 0x00;
    fix_sum(bgrt, sizeof(bgrt), 9);
    CHECK_EQ(find(&b), GK3_OK);                 /* 没标"已显示"照样用 */
    build();
    bgrt[39] = 1;
    fix_sum(bgrt, sizeof(bgrt), 9);
    CHECK_EQ(find(&b), GK3_EINVAL);
    build();
    bmp[0] = 'P';
    CHECK_EQ(find(&b), GK3_EMAGIC);
    build();
    put32(bmp + 2, 0);
    CHECK_EQ(find(&b), GK3_ERANGE);
    build();
    put32(bmp + 2, (64u << 20) + 1);
    CHECK_EQ(find(&b), GK3_ERANGE);
}

/* w×h、bpp位的BMP：像素(x,y)（y从上往下数）的蓝、绿、红是 x+16y、0x40+x、0x80+y */
static uint8_t *make_bmp(uint32_t w, uint32_t h, unsigned bpp, bool top_down, size_t *len)
{
    uint32_t stride = (w * (bpp / 8) + 3) & ~3u;
    *len = 54 + (size_t)stride * h;
    uint8_t *b = calloc(1, *len);
    b[0] = 'B';
    b[1] = 'M';
    put32(b + 2, (uint32_t)*len);
    put32(b + 10, 54);
    put32(b + 14, 40);
    put32(b + 18, w);
    put32(b + 22, top_down ? (uint32_t)-(int32_t)h : h);
    put16(b + 26, 1);
    put16(b + 28, (uint16_t)bpp);
    for (uint32_t y = 0; y < h; y++) {
        uint8_t *row = b + 54 + (size_t)stride * (top_down ? y : h - 1 - y);
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *p = row + x * (bpp / 8);
            p[0] = (uint8_t)(x + 16 * y);
            p[1] = (uint8_t)(0x40 + x);
            p[2] = (uint8_t)(0x80 + y);
            if (bpp == 32)
                p[3] = 0xee;
        }
    }
    return b;
}

static bool pixels_ok(const uint8_t *px, uint32_t w, uint32_t h)
{
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t *p = px + 4 * ((size_t)y * w + x);
            if (p[0] != (uint8_t)(x + 16 * y) || p[1] != (uint8_t)(0x40 + x) || p[2] != (uint8_t)(0x80 + y) || p[3])
                return false;
        }
    return true;
}

static void test_decode(void)
{
    static const struct {
        uint32_t w, h;
        unsigned bpp;
        bool top_down;
    } c[] = {{3, 2, 24, false}, {5, 3, 24, true}, {4, 4, 32, false}, {7, 1, 32, true}, {1, 1, 24, false}};
    for (size_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        size_t len;
        uint32_t w = 0, h = 0;
        uint8_t *b = make_bmp(c[i].w, c[i].h, c[i].bpp, c[i].top_down, &len);
        uint8_t *px = malloc(4 * (size_t)c[i].w * c[i].h);
        CHECK(gk3_bmp_size(b, len, &w, &h) == GK3_OK && w == c[i].w && h == c[i].h, "%ux%u %u位 的宽高", c[i].w,
              c[i].h, c[i].bpp);
        CHECK(gk3_bmp_decode(b, len, px, (size_t)w * h) == GK3_OK && pixels_ok(px, w, h),
              "%ux%u %u位 %s 的像素与行序", c[i].w, c[i].h, c[i].bpp, c[i].top_down ? "自上而下" : "自下而上");
        CHECK_EQ(gk3_bmp_decode(b, len, px, (size_t)w * h - 1), GK3_ENOSPC);
        CHECK_EQ(gk3_bmp_size(b, len - 1, &w, &h), GK3_ERANGE);         /* 最后一行少一个字节 */
        free(px);
        free(b);
    }

    size_t len;
    uint32_t w, h;
    uint8_t *b = make_bmp(3, 2, 24, false, &len);
    uint8_t save[64];
    memcpy(save, b, sizeof(save));
#define BAD(what, expect, ...)                                                                           \
    do {                                                                                                 \
        memcpy(b, save, sizeof(save));                                                                   \
        __VA_ARGS__;                                                                                     \
        CHECK(gk3_bmp_size(b, len, &w, &h) == (expect), "%s", what);                                     \
    } while (0)
    BAD("不是BM开头", GK3_EMAGIC, b[1] = 'X');
    BAD("信息头小于40字节（OS/2的12字节头）", GK3_EINVAL, put32(b + 14, 12));
    BAD("平面数不是1", GK3_EINVAL, put16(b + 26, 2));
    BAD("8位调色板", GK3_EINVAL, put16(b + 28, 8));
    BAD("16位", GK3_EINVAL, put16(b + 28, 16));
    BAD("RLE压缩", GK3_EINVAL, put32(b + 30, 1));
    BAD("BI_BITFIELDS", GK3_EINVAL, put32(b + 30, 3));
    BAD("宽为0", GK3_EINVAL, put32(b + 18, 0));
    BAD("宽为负", GK3_EINVAL, put32(b + 18, (uint32_t)-3));
    BAD("宽超过8192", GK3_EINVAL, put32(b + 18, 8193));
    BAD("高为0", GK3_EINVAL, put32(b + 22, 0));
    BAD("高为INT32_MIN", GK3_EINVAL, put32(b + 22, 0x80000000u));
    BAD("高超过8192（自上而下）", GK3_EINVAL, put32(b + 22, (uint32_t)-8193));
    BAD("像素数据偏移压在信息头上", GK3_EINVAL, put32(b + 10, 40));
    BAD("像素数据偏移越过文件末尾", GK3_ERANGE, put32(b + 10, 0xfffffff0u));
    BAD("高写大了，像素数据越过文件末尾", GK3_ERANGE, put32(b + 22, 3));
    BAD("信息头大小越过文件末尾", GK3_EINVAL, put32(b + 14, 0xffffff00u));
#undef BAD
    memcpy(b, save, sizeof(save));
    CHECK_EQ(gk3_bmp_size(b, 53, &w, &h), GK3_ERANGE);
    CHECK_EQ(gk3_bmp_size(b, 1, &w, &h), GK3_ERANGE);
    CHECK_EQ(gk3_bmp_size(NULL, 100, &w, &h), GK3_ERANGE);
    free(b);
}

/* 正常启动Android追加drm_client_lib.active=与quiet；boot镜像里已有的键照它的 */
static void test_cmdline_drm(void)
{
    char out[512];
    gk3_android_args a = {.slot = 0, .quiet_screen = true};
    CHECK_EQ(gk3_cmdline_android("console=tty0 loglevel=7", &a, out, sizeof(out)), GK3_OK);
    CHECK_STR(out, "console=tty0 loglevel=7 androidboot.slot_suffix=_a drm_client_lib.active= quiet");
    CHECK_EQ(gk3_cmdline_android("drm_client_lib.active=fbdev quiet", &a, out, sizeof(out)), GK3_OK);
    CHECK_STR(out, "drm_client_lib.active=fbdev quiet androidboot.slot_suffix=_a");
    CHECK_EQ(gk3_cmdline_android("quietx=1", &a, out, sizeof(out)), GK3_OK);
    CHECK_STR(out, "quietx=1 androidboot.slot_suffix=_a drm_client_lib.active= quiet");
    a.quiet_screen = false;
    CHECK_EQ(gk3_cmdline_android("console=tty0", &a, out, sizeof(out)), GK3_OK);
    CHECK_STR(out, "console=tty0 androidboot.slot_suffix=_a");
    a.quiet_screen = true;
    static const char want[] = "androidboot.slot_suffix=_a drm_client_lib.active= quiet";
    CHECK_EQ(gk3_cmdline_android("", &a, out, sizeof(want) - 1), GK3_ENOSPC);     /* 放不下结尾的NUL */
    CHECK_EQ(gk3_cmdline_android("", &a, out, sizeof(want)), GK3_OK);
    CHECK_STR(out, want);
}

void test_bgrt(void)
{
    test_find();
    test_decode();
    test_cmdline_drm();
}
