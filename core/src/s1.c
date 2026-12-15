/* libgk3core：两级加载 —— 第一级与第二级之间的约定（布局与规则见 gk3core.h "两级加载"一节）：第二级的标记检查、
 * 第一级的选槽、第一级交给第二级的 LoadOptions 与第二级对它的解析，以及 GK3 记录里剩下的 last_slot。
 *
 * 纯函数、无 I/O：读盘、加载第二级都由调用方（第一级 efi/stage1/stage1.c、第二级）做，这里只改调用方给的缓冲区。
 * freestanding：不做结构体整体赋值或初始化（编译器会为它生成 memcpy / memset 调用）。 */
#include "gk3core.h"

#define O_S2_MAGIC   384
#define O_S2_LAYOUT  388
#define O_LAST_SLOT  528

_Static_assert(O_S2_MAGIC == GK3_REC_S2_OFF && O_LAST_SLOT + 1 == GK3_REC_S2_END, "版本块的范围");

/* ------------------------------------------------------------------ 版本串 */

bool gk3_s2_ver_ok(const char *v)
{
    size_t n;
    if (!v)
        return false;
    n = gk3_strnlen(v, GK3_S2_VER_MAX + 1);
    if (n == 0 || n > GK3_S2_VER_MAX)
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = v[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '+' || c == '-'))
            return false;
    }
    return !(n == 1 && v[0] == '.') && !(n == 2 && v[0] == '.' && v[1] == '.');
}

/* ------------------------------------------------------------------ GK3 记录里的 last_slot */

static bool block_present(const uint8_t *rec)
{
    return gk3_le32(rec + O_S2_MAGIC) == GK3_S2_MAGIC && rec[O_S2_LAYOUT] >= 1;
}

uint8_t gk3_rec_last_slot(const uint8_t *rec)
{
    if (!block_present(rec))
        return 0;
    return rec[O_LAST_SLOT] <= 2 ? rec[O_LAST_SLOT] : 0;
}

void gk3_rec_set_last_slot(uint8_t *rec, uint8_t v)
{
    if (!block_present(rec)) {
        gk3_put_le32(rec + O_S2_MAGIC, GK3_S2_MAGIC);
        rec[O_S2_LAYOUT] = GK3_S2_LAYOUT;
    }
    rec[O_LAST_SLOT] = v <= 2 ? v : 0;
}

/* ------------------------------------------------------------------ 第二级的标记 */

#define PE_MACHINE_ARM64   0xAA64u
#define PE_OPT_MAGIC_PE32P 0x20Bu
#define PE_SUBSYS_EFI_APP  10u

gk3_err gk3_s2img_check(const uint8_t *p, size_t n, char *ver)
{
    static const char marker[] = GK3_S2_MARKER;
    const size_t ml = sizeof(marker) - 1;
    if (ver)
        ver[0] = 0;
    if (!p || n < 0x40 || p[0] != 'M' || p[1] != 'Z')
        return GK3_EMAGIC;
    uint32_t pe = gk3_le32(p + 0x3c);
    /* PE 签名 4 + COFF 头 20 + 可选头里读到 subsystem（偏移 68，2 字节）为止 */
    if (pe > n || n - pe < 4 + 20 + 70)
        return GK3_EINVAL;
    if (gk3_memcmp(p + pe, "PE\0\0", 4))
        return GK3_EMAGIC;
    const uint8_t *coff = p + pe + 4, *opt = coff + 20;
    if (gk3_le16(coff) != PE_MACHINE_ARM64 || gk3_le16(coff + 16) < 70 || gk3_le16(opt) != PE_OPT_MAGIC_PE32P ||
        gk3_le16(opt + 68) != PE_SUBSYS_EFI_APP)
        return GK3_EINVAL;
    /* 标记：取第一处后接合规版本串、以 NUL 结尾的（数据里偶然出现的同样字节不算） */
    for (size_t i = 0; i + ml < n; i++) {
        if (p[i] != (uint8_t)marker[0] || gk3_memcmp(p + i, marker, ml))
            continue;
        const char *v = (const char *)p + i + ml;
        size_t room = n - i - ml, k = gk3_strnlen(v, room < GK3_S2_VER_MAX + 1 ? room : GK3_S2_VER_MAX + 1);
        if (k >= room || k > GK3_S2_VER_MAX)
            continue;                            /* 没有 NUL 结尾，或太长 */
        char tmp[GK3_S2_VER_MAX + 1];
        gk3_memcpy(tmp, v, k);
        tmp[k] = 0;
        if (!gk3_s2_ver_ok(tmp))
            continue;
        if (ver)
            gk3_memcpy(ver, tmp, k + 1);
        return GK3_OK;
    }
    return GK3_ENOENT;
}

/* ------------------------------------------------------------------ 第一级的选槽 */

void gk3_s1_select(uint8_t bc[32], unsigned hint, uint8_t merge_status, bool attempt, gk3_sel *out)
{
    uint8_t tmp[32];
    if (attempt) {
        gk3_select_slot(bc, hint, merge_status, out);
        return;
    }
    gk3_memcpy(tmp, bc, 32);
    gk3_select_slot(tmp, hint, merge_status, out);
    out->decremented = false;
    out->tries_after = out->tries_before;
}

static const char *const kSelName[GK3_S1SEL_COUNT] = {"boot", "bcab_invalid", "noslot", "merging", "forced"};

const char *gk3_s1sel_name(gk3_s1sel k)
{
    return (unsigned)k < GK3_S1SEL_COUNT ? kSelName[k] : "?";
}

/* ------------------------------------------------------------------ 交给第二级的 LoadOptions */

static bool ws16(uint16_t c) { return c == ' ' || c == '\t'; }

/* 词 w[0..n) 是否以 ASCII 前缀 k 开头 */
static bool word_has_prefix(const uint16_t *w, size_t n, const char *k)
{
    size_t kl = gk3_strnlen(k, 16);
    if (n < kl)
        return false;
    for (size_t i = 0; i < kl; i++)
        if (w[i] != (uint8_t)k[i])
            return false;
    return true;
}

static size_t put16(uint16_t *out, size_t o, size_t cap, const char *s)
{
    for (; *s; s++, o++)
        if (o < cap)
            out[o] = (uint8_t)*s;
    return o;
}

long gk3_s1_loadopts(const uint16_t *in, size_t in_chars, const gk3_s1info *info, uint16_t *out, size_t out_chars)
{
    /* gk3.s1 开头的都是第一级的键（含 ABI 1 的 gk3.s1why=）；gk3.ver= gk3.trial= 是 ABI 1 的 */
    static const char *const ours[] = {"gk3.s1", "gk3.ver=", "gk3.trial="};
    char w[8];
    size_t o = 0, n = 0;
    if (!out || !out_chars || !info || !gk3_s2_ver_ok(info->s1ver) || info->slot > 1 ||
        (unsigned)info->sel >= GK3_S1SEL_COUNT || info->n_bad > GK3_S1_BAD_MAX)
        return -1;
    for (unsigned i = 0; i < info->n_bad; i++)
        if (info->bad[i].slot > 1 || info->bad[i].why < GK3_BOOTC_NO_S2 || info->bad[i].why > GK3_BOOTC_MAX)
            return -1;
    if (in)
        while (n < in_chars && in[n])
            n++;
    for (size_t i = 0; i < n;) {
        size_t s, e;
        bool drop = false;
        while (i < n && ws16(in[i]))
            i++;
        if (i >= n)
            break;
        for (s = i, e = i; e < n && !ws16(in[e]); e++)
            ;
        for (size_t k = 0; k < sizeof(ours) / sizeof(ours[0]) && !drop; k++)
            drop = word_has_prefix(in + s, e - s, ours[k]);
        if (!drop) {
            if (o) {
                if (o < out_chars)
                    out[o] = ' ';
                o++;
            }
            for (size_t k = s; k < e; k++, o++)
                if (o < out_chars)
                    out[o] = in[k];
        }
        i = e;
    }
    if (o)
        o = put16(out, o, out_chars, " ");
    o = put16(out, o, out_chars, "gk3.s1=");
    o = put16(out, o, out_chars, info->s1ver);
    w[0] = (char)('0' + GK3_S1_ABI);
    w[1] = 0;
    o = put16(out, o, out_chars, " gk3.s1abi=");
    o = put16(out, o, out_chars, w);
    o = put16(out, o, out_chars, info->slot ? " gk3.s1slot=b" : " gk3.s1slot=a");
    o = put16(out, o, out_chars, " gk3.s1sel=");
    o = put16(out, o, out_chars, kSelName[info->sel]);
    o = put16(out, o, out_chars, info->tried ? " gk3.s1tried=1" : " gk3.s1tried=0");
    for (unsigned i = 0; i < info->n_bad; i++) {
        o = put16(out, o, out_chars, i ? "," : " gk3.s1bad=");
        w[0] = (char)('a' + info->bad[i].slot);
        w[1] = (char)('0' + info->bad[i].why);
        w[2] = 0;
        o = put16(out, o, out_chars, w);
    }
    if (o >= out_chars) {
        out[out_chars - 1] = 0;
        return -1;
    }
    out[o] = 0;
    return (long)o;
}

void gk3_s1_opts_ascii(const uint16_t *in, size_t in_chars, char *out, size_t cap)
{
    size_t o = 0;
    if (!out || !cap)
        return;
    for (size_t i = 0; in && i < in_chars && in[i] && o + 1 < cap; i++)
        out[o++] = ws16(in[i]) ? ' ' : in[i] >= 0x20 && in[i] < 0x7f ? (char)in[i] : '?';
    out[o] = 0;
}

/* ------------------------------------------------------------------ 第二级读这些键 */

/* 找以 key 开头的词（词以空格或制表符分隔），值拷进 out（到空白为止）；没有返回 false，放不下按不合规（*fit = false） */
static bool word_get(const char *s, const char *key, char *out, size_t cap, bool *fit)
{
    size_t kl = gk3_strnlen(key, 32);
    *fit = true;
    for (size_t i = 0; s[i];) {
        size_t e;
        while (s[i] == ' ' || s[i] == '\t')
            i++;
        if (!s[i])
            break;
        for (e = i; s[e] && s[e] != ' ' && s[e] != '\t'; e++)
            ;
        if (e - i >= kl && !gk3_memcmp(s + i, key, kl)) {
            size_t vl = e - i - kl;
            if (vl + 1 > cap) {
                *fit = false;
                out[0] = 0;
                return true;
            }
            gk3_memcpy(out, s + i + kl, vl);
            out[vl] = 0;
            return true;
        }
        i = e;
    }
    return false;
}

static bool str_is(const char *a, const char *b)
{
    size_t n = gk3_strnlen(b, 32);
    return gk3_strnlen(a, 33) == n && !gk3_memcmp(a, b, n);
}

gk3_err gk3_s1_parse(const char *opts, gk3_s1info *out)
{
    char v[3 * GK3_S1_BAD_MAX + 8];
    char s1[GK3_S2_VER_MAX + 2];
    bool fit;
    gk3_memset(out, 0, sizeof(*out));
    if (!opts || !word_get(opts, "gk3.s1=", s1, sizeof(s1), &fit))
        return GK3_ENOENT;
    if (!fit || !gk3_s2_ver_ok(s1))
        return GK3_EINVAL;
    gk3_memcpy(out->s1ver, s1, gk3_strnlen(s1, GK3_S2_VER_MAX) + 1);
    if (!word_get(opts, "gk3.s1abi=", v, sizeof(v), &fit) || !fit || !str_is(v, "2"))
        return GK3_EINVAL;
    if (!word_get(opts, "gk3.s1slot=", v, sizeof(v), &fit) || !fit || !(str_is(v, "a") || str_is(v, "b")))
        return GK3_EINVAL;
    out->slot = (unsigned)(v[0] - 'a');
    if (!word_get(opts, "gk3.s1sel=", v, sizeof(v), &fit) || !fit)
        return GK3_EINVAL;
    out->sel = GK3_S1SEL_COUNT;
    for (unsigned k = 0; k < GK3_S1SEL_COUNT; k++)
        if (str_is(v, kSelName[k]))
            out->sel = (gk3_s1sel)k;
    if (out->sel == GK3_S1SEL_COUNT)
        return GK3_EINVAL;
    if (!word_get(opts, "gk3.s1tried=", v, sizeof(v), &fit) || !fit || !(str_is(v, "0") || str_is(v, "1")))
        return GK3_EINVAL;
    out->tried = v[0] == '1';
    if (out->tried && out->sel != GK3_S1SEL_BOOT)
        return GK3_EINVAL;                       /* 第一级只为 gk3_select_slot 选出的槽扣 */
    if (word_get(opts, "gk3.s1bad=", v, sizeof(v), &fit)) {
        size_t i = 0;
        if (!fit || !v[0])
            return GK3_EINVAL;
        for (;;) {
            if (out->n_bad >= GK3_S1_BAD_MAX || (v[i] != 'a' && v[i] != 'b') || v[i + 1] < '0' + (int)GK3_BOOTC_NO_S2 ||
                v[i + 1] > '0' + (int)GK3_BOOTC_MAX)
                return GK3_EINVAL;
            out->bad[out->n_bad].slot = (uint8_t)(v[i] - 'a');
            out->bad[out->n_bad].why = (uint8_t)(v[i + 1] - '0');
            out->n_bad++;
            i += 2;
            if (!v[i])
                break;
            if (v[i] != ',')
                return GK3_EINVAL;
            i++;
        }
    }
    return GK3_OK;
}
