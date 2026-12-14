/* 开机Logo（README §5.10）：经ACPI表找固件的BGRT（Boot Graphics Resource Table），解码它指向的BMP。
 * 只读调用者给的内存：UEFI里ACPI表与图片都按物理地址恒等映射，主机测试则在自己的内存里拼表。
 * RSDP、XSDT、每一张BGRT都先核对签名、长度与校验和，再用其中的字段；BMP的每一次读取都落在文件头给出的
 * 文件大小之内（同Linux的efi-bgrt）。 */
#include "gk3core.h"

#define TABLE_MAX 0x10000u          /* 远大于任何RSDP、XSDT、BGRT */
#define BMP_MAX   (64u << 20)       /* 2560×1600的32位BMP是16 MiB */
#define DIM_MAX   8192u

static const uint8_t *ptr64(const uint8_t *p)
{
    return (const uint8_t *)(uintptr_t)gk3_le64(p);
}

static bool sums_to_zero(const uint8_t *p, uint32_t n)
{
    uint8_t s = 0;
    for (uint32_t i = 0; i < n; i++)
        s = (uint8_t)(s + p[i]);
    return s == 0;
}

/* 一张BGRT：版本在36（1）、状态在38（bit 2:1是固件画Logo时的旋转，ACPI 6.2起）、图片类型在39（0=BMP）、
 * 图片地址在40、x在48、y在52 */
static gk3_err check_bgrt(const uint8_t *t, gk3_bgrt *out)
{
    uint32_t len = gk3_le32(t + 4);
    if (len < 56 || len > TABLE_MAX)
        return GK3_ERANGE;
    if (!sums_to_zero(t, len))
        return GK3_ECRC;
    if (gk3_le16(t + 36) != 1)
        return GK3_EVERSION;
    if (t[39] != 0 || (t[38] & 0x06))
        return GK3_EINVAL;
    const uint8_t *img = ptr64(t + 40);
    if (!img || img[0] != 'B' || img[1] != 'M')
        return GK3_EMAGIC;
    uint32_t size = gk3_le32(img + 2);
    if (size < 54 || size > BMP_MAX)
        return GK3_ERANGE;
    out->bmp = img;
    out->bmp_len = size;
    out->x = gk3_le32(t + 48);
    out->y = gk3_le32(t + 52);
    return GK3_OK;
}

gk3_err gk3_bgrt_find(const uint8_t *rsdp, gk3_bgrt *out)
{
    gk3_bgrt cur = {0}, found = {0};
    gk3_err r = GK3_ENOENT;
    unsigned n = 0, used = 0;

    gk3_memset(out, 0, sizeof(*out));
    /* ACPI 2.0 RSDP："RSD PTR "、修订号在15（≥2才有XSDT）、长度在20、XSDT地址在24，扩展校验和覆盖整个长度 */
    if (!rsdp)
        return GK3_ENOENT;
    if (gk3_memcmp(rsdp, "RSD PTR ", 8))
        return GK3_EMAGIC;
    if (rsdp[15] < 2)
        return GK3_ENOENT;
    uint32_t len = gk3_le32(rsdp + 20);
    if (len < 36 || len > TABLE_MAX)
        return GK3_ERANGE;
    if (!sums_to_zero(rsdp, len))
        return GK3_ECRC;

    /* XSDT：36字节的表头，之后是64位的表地址 */
    const uint8_t *xsdt = ptr64(rsdp + 24);
    if (!xsdt)
        return GK3_ENOENT;
    if (gk3_memcmp(xsdt, "XSDT", 4))
        return GK3_EMAGIC;
    len = gk3_le32(xsdt + 4);
    if (len < 36 || len > TABLE_MAX || (len - 36) % 8)
        return GK3_ERANGE;
    if (!sums_to_zero(xsdt, len))
        return GK3_ECRC;

    /* 每一张都核对，最后一张合格的为准 */
    for (uint32_t off = 36; off < len; off += 8) {
        const uint8_t *t = ptr64(xsdt + off);
        if (!t || gk3_memcmp(t, "BGRT", 4))
            continue;
        n++;
        gk3_err e = check_bgrt(t, &cur);
        if (e == GK3_OK) {
            found = cur;
            used = n;
        } else if (!used) {
            r = e;
        }
    }
    if (used) {
        *out = found;
        r = GK3_OK;
    }
    out->count = n;
    out->index = used;
    return r;
}

/* BMP：文件头14字节（"BM"、文件大小、保留、像素数据的偏移在10），信息头从14起（大小在14，≥40；宽在18、高在22，
 * 都是有符号数，高为负表示自上而下；平面数在26，须为1；位数在28；压缩方式在30，只认0即不压缩）。
 * 每行按4字节对齐。 */
typedef struct {
    uint32_t w, h, bpp;
    bool top_down;
    uint32_t off;
    uint64_t stride;
} bmp_info;

static gk3_err bmp_parse(const uint8_t *b, size_t len, bmp_info *bi)
{
    if (!b || len < 2)
        return GK3_ERANGE;
    if (b[0] != 'B' || b[1] != 'M')
        return GK3_EMAGIC;
    if (len < 54)
        return GK3_ERANGE;
    uint32_t hs = gk3_le32(b + 14);
    if (hs < 40 || hs > len - 14)
        return GK3_EINVAL;
    int32_t sw = (int32_t)gk3_le32(b + 18), sh = (int32_t)gk3_le32(b + 22);
    if (gk3_le16(b + 26) != 1 || gk3_le32(b + 30) != 0)
        return GK3_EINVAL;
    bi->bpp = gk3_le16(b + 28);
    if (bi->bpp != 24 && bi->bpp != 32)
        return GK3_EINVAL;
    if (sw <= 0 || (uint32_t)sw > DIM_MAX || sh == 0)
        return GK3_EINVAL;
    bi->top_down = sh < 0;
    uint64_t uh = sh < 0 ? (uint64_t)(-(int64_t)sh) : (uint64_t)sh;
    if (uh > DIM_MAX)
        return GK3_EINVAL;
    bi->w = (uint32_t)sw;
    bi->h = (uint32_t)uh;
    bi->stride = ((uint64_t)bi->w * (bi->bpp / 8) + 3) & ~(uint64_t)3;
    bi->off = gk3_le32(b + 10);
    if (bi->off < 14 + hs)
        return GK3_EINVAL;
    if ((uint64_t)bi->off + bi->stride * bi->h > len)
        return GK3_ERANGE;
    return GK3_OK;
}

gk3_err gk3_bmp_size(const uint8_t *bmp, size_t len, uint32_t *w, uint32_t *h)
{
    bmp_info bi;
    gk3_err e = bmp_parse(bmp, len, &bi);
    if (e)
        return e;
    *w = bi.w;
    *h = bi.h;
    return GK3_OK;
}

gk3_err gk3_bmp_decode(const uint8_t *bmp, size_t len, uint8_t *px, size_t px_count)
{
    bmp_info bi;
    gk3_err e = bmp_parse(bmp, len, &bi);
    if (e)
        return e;
    if ((uint64_t)bi.w * bi.h > px_count)
        return GK3_ENOSPC;
    uint32_t step = bi.bpp / 8;
    for (uint32_t r = 0; r < bi.h; r++) {
        const uint8_t *src = bmp + bi.off + bi.stride * (bi.top_down ? r : bi.h - 1 - r);
        uint8_t *dst = px + (size_t)r * bi.w * 4;
        for (uint32_t c = 0; c < bi.w; c++, src += step, dst += 4) {
            dst[0] = src[0];    /* 蓝 */
            dst[1] = src[1];    /* 绿 */
            dst[2] = src[2];    /* 红 */
            dst[3] = 0;
        }
    }
    return GK3_OK;
}
