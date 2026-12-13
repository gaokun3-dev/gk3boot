/* libgk3core：两级加载 —— GK3 记录里的第二级版本块、版本串、登记文件、第一级的决定（布局与规则见 gk3core.h
 * "第二级版本块"一节）。
 *
 * 纯函数、无 I/O：读盘、列目录、加载第二级都由调用方（第一级 efi/stage1/stage1.c、第二级、HAL、安装器）做，
 * 这里只改调用方给的缓冲区。freestanding：不做结构体整体赋值或初始化（编译器会为它生成 memcpy / memset 调用）。 */
#include "gk3core.h"

#define O_S2_MAGIC   384
#define O_S2_LAYOUT  388
#define O_TRIAL_ST   389
#define O_TRIAL_LEFT 390
#define O_TRIAL_SLOT 391
#define O_REQ_ID     392
#define O_TRIAL_VER  400
#define O_CUR_VER    464
#define O_LAST_SLOT  528
#define VER_FIELD    64

_Static_assert(O_S2_MAGIC == GK3_REC_S2_OFF && O_LAST_SLOT + 1 == GK3_REC_S2_END, "版本块的范围");
_Static_assert(O_TRIAL_VER + VER_FIELD == O_CUR_VER && O_CUR_VER + VER_FIELD == O_LAST_SLOT, "版本块字段重叠");
_Static_assert(GK3_S2_VER_MAX + 1 == VER_FIELD, "版本串字段 = 最长 63 个字符 + NUL");

/* ------------------------------------------------------------------ 版本串 */

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }
static bool dig(char c) { return c >= '0' && c <= '9'; }

static bool ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (lower(*a) != lower(*b))
            return false;
    return *a == *b;
}

bool gk3_s2_ver_ok(const char *v)
{
    /* EFI/gk3boot/ 下的保留名（不分大小写）：版本目录不能叫这些名字，HAL 回收目录时也据此不碰它们 */
    static const char *const reserved[] = {"gk3boot.efi", "current", "trial", "log", "probe"};
    size_t n;
    if (!v)
        return false;
    n = gk3_strnlen(v, GK3_S2_VER_MAX + 1);
    if (n == 0 || n > GK3_S2_VER_MAX)
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = v[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || dig(c) || c == '.' || c == '_' || c == '+' ||
              c == '-'))
            return false;
    }
    if (ieq(v, ".") || ieq(v, ".."))
        return false;
    for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++)
        if (ieq(v, reserved[i]))
            return false;
    if (n >= 4 && ieq(v + n - 4, ".new"))
        return false;
    return true;
}

bool gk3_s2_ver_eq(const char *a, const char *b)
{
    return a && b && a[0] && ieq(a, b);
}

int gk3_s2_ver_cmp(const char *a, const char *b)
{
    size_t i = 0, j = 0;
    while (a[i] && b[j]) {
        if (dig(a[i]) && dig(b[j])) {
            /* 数字段：去掉前导零后先比位数、再逐位比 */
            size_t si = i, sj = j, ni, nj;
            while (a[si] == '0')
                si++;
            while (b[sj] == '0')
                sj++;
            for (ni = si; dig(a[ni]); ni++)
                ;
            for (nj = sj; dig(b[nj]); nj++)
                ;
            if (ni - si != nj - sj)
                return ni - si < nj - sj ? -1 : 1;
            for (size_t k = 0; k < ni - si; k++)
                if (a[si + k] != b[sj + k])
                    return a[si + k] < b[sj + k] ? -1 : 1;
            i = ni;
            j = nj;
            continue;
        }
        if (a[i] != b[j])
            return (unsigned char)a[i] < (unsigned char)b[j] ? -1 : 1;
        i++;
        j++;
    }
    if (a[i] || b[j])
        return a[i] ? 1 : -1;
    /* 按段比相同（只差前导零）：再逐字节比，只有完全相同的串才相等 */
    for (i = 0; a[i] == b[i]; i++)
        if (!a[i])
            return 0;
    return (unsigned char)a[i] < (unsigned char)b[i] ? -1 : 1;
}

/* ------------------------------------------------------------------ 版本块 */

static void ver_get(const uint8_t *f, char out[VER_FIELD])
{
    size_t n = gk3_strnlen((const char *)f, VER_FIELD);
    gk3_memset(out, 0, VER_FIELD);
    if (n == VER_FIELD)
        return;                          /* 64 个字符没有 NUL：不合规 */
    gk3_memcpy(out, f, n);
    if (!gk3_s2_ver_ok(out))
        gk3_memset(out, 0, VER_FIELD);
}

static void ver_put(uint8_t *f, const char *v)
{
    gk3_memset(f, 0, VER_FIELD);
    if (gk3_s2_ver_ok(v))
        gk3_memcpy(f, v, gk3_strnlen(v, GK3_S2_VER_MAX));
}

static void ver_copy(char dst[VER_FIELD], const char *src)
{
    gk3_memset(dst, 0, VER_FIELD);
    if (src)
        gk3_memcpy(dst, src, gk3_strnlen(src, GK3_S2_VER_MAX));
}

static bool block_present(const uint8_t *rec)
{
    return gk3_le32(rec + O_S2_MAGIC) == GK3_S2_MAGIC && rec[O_S2_LAYOUT] >= 1;
}

void gk3_rec_s2_get(const uint8_t *rec, gk3_s2rec *out)
{
    uint8_t v;
    gk3_memset(out, 0, sizeof(*out));
    if (!block_present(rec))
        return;
    out->present = true;
    v = rec[O_TRIAL_ST];
    out->trial_state = v <= GK3_S2T_FAILED ? (gk3_s2t)v : GK3_S2T_NONE;
    v = rec[O_TRIAL_LEFT];
    out->trial_left = v > GK3_S2_TRIES_MAX ? (uint8_t)GK3_S2_TRIES_MAX : v;
    v = rec[O_TRIAL_SLOT];
    out->trial_slot = v <= 1 ? v : (uint8_t)GK3_S2_SLOT_ANY;
    out->req_id = gk3_le64(rec + O_REQ_ID);
    ver_get(rec + O_TRIAL_VER, out->trial_ver);
    ver_get(rec + O_CUR_VER, out->cur_ver);
    v = rec[O_LAST_SLOT];
    out->last_slot = v <= 2 ? v : 0;
}

void gk3_rec_s2_put(uint8_t *rec, const gk3_s2rec *in)
{
    if (!block_present(rec)) {
        gk3_put_le32(rec + O_S2_MAGIC, GK3_S2_MAGIC);
        rec[O_S2_LAYOUT] = GK3_S2_LAYOUT;
    }
    rec[O_TRIAL_ST] = (unsigned)in->trial_state <= GK3_S2T_FAILED ? (uint8_t)in->trial_state : 0;
    rec[O_TRIAL_LEFT] = in->trial_left > GK3_S2_TRIES_MAX ? (uint8_t)GK3_S2_TRIES_MAX : in->trial_left;
    rec[O_TRIAL_SLOT] = in->trial_slot <= 1 ? in->trial_slot : (uint8_t)GK3_S2_SLOT_ANY;
    gk3_put_le64(rec + O_REQ_ID, in->req_id);
    ver_put(rec + O_TRIAL_VER, in->trial_ver);
    ver_put(rec + O_CUR_VER, in->cur_ver);
    rec[O_LAST_SLOT] = in->last_slot <= 2 ? in->last_slot : 0;
}

/* 清空试启动字段（采纳的登记等于当前版本时；与 HAL 提交时的写法相同） */
static void trial_clear(gk3_s2rec *s)
{
    s->trial_state = GK3_S2T_NONE;
    s->trial_left = 0;
    s->trial_slot = GK3_S2_SLOT_ANY;
    gk3_memset(s->trial_ver, 0, sizeof(s->trial_ver));
}

/* ------------------------------------------------------------------ 登记文件 */

static const char kReqHead[] = "GK3TRIAL 1";

static bool key_is(const uint8_t *line, size_t n, const char *key, size_t *vofs)
{
    size_t k = gk3_strnlen(key, 16);
    if (n < k + 1 || gk3_memcmp(line, key, k) || line[k] != '=')
        return false;
    *vofs = k + 1;
    return true;
}

gk3_err gk3_s2req_parse(const uint8_t *buf, size_t len, gk3_s2req *out)
{
    const size_t hl = sizeof(kReqHead) - 1;
    unsigned seen = 0;
    size_t p, e, vo;
    gk3_memset(out, 0, sizeof(*out));
    if (!buf || len > GK3_S2REQ_MAX || len < hl + 1 || gk3_memcmp(buf, kReqHead, hl) || buf[hl] != '\n')
        goto bad;
    for (size_t i = 0; i < len; i++)
        if (buf[i] == 0 || buf[i] >= 0x80)
            goto bad;                    /* 只认 ASCII */
    for (p = hl + 1; p < len; p = e + 1) {
        const uint8_t *l = buf + p;
        size_t n, vn;
        for (e = p; e < len && buf[e] != '\n'; e++)
            ;
        n = e - p;                       /* 最后一行可以不带换行 */
        if (key_is(l, n, "version", &vo)) {
            if ((seen & 1) || (vn = n - vo) > GK3_S2_VER_MAX || vn == 0)
                goto bad;
            gk3_memcpy(out->ver, l + vo, vn);
            out->ver[vn] = 0;
            if (!gk3_s2_ver_ok(out->ver))
                goto bad;
            seen |= 1;
        } else if (key_is(l, n, "slot", &vo)) {
            if ((seen & 2) || n - vo != 1 || (l[vo] != 'a' && l[vo] != 'b'))
                goto bad;
            out->slot = (uint8_t)(l[vo] - 'a');
            seen |= 2;
        } else if (key_is(l, n, "tries", &vo)) {
            if ((seen & 4) || n - vo != 1 || l[vo] < '1' || l[vo] > '0' + GK3_S2_TRIES_MAX)
                goto bad;
            out->tries = (uint8_t)(l[vo] - '0');
            seen |= 4;
        } else if (key_is(l, n, "id", &vo)) {
            uint64_t id = 0;
            if ((seen & 8) || n - vo != 16)
                goto bad;
            for (size_t i = 0; i < 16; i++) {
                uint8_t c = l[vo + i];
                if (dig((char)c))
                    id = id << 4 | (uint64_t)(c - '0');
                else if (c >= 'a' && c <= 'f')
                    id = id << 4 | (uint64_t)(c - 'a' + 10);
                else
                    goto bad;            /* 只认小写 */
            }
            if (!id)
                goto bad;
            out->id = id;
            seen |= 8;
        }
        /* 其余的行（不认识的键、空行）忽略 */
    }
    if (seen != 15)
        goto bad;
    return GK3_OK;
bad:
    gk3_memset(out, 0, sizeof(*out));
    return GK3_EINVAL;
}

static size_t put_str(char *out, size_t o, size_t cap, const char *s)
{
    for (; *s; s++, o++)
        if (o < cap)
            out[o] = *s;
    return o;
}

long gk3_s2req_format(const gk3_s2req *r, char *out, size_t cap)
{
    static const char hx[] = "0123456789abcdef";
    char tail[2] = {0, 0};
    size_t o = 0;
    if (!r || !gk3_s2_ver_ok(r->ver) || r->slot > 1 || r->tries < 1 || r->tries > GK3_S2_TRIES_MAX || !r->id || !cap)
        return -1;
    o = put_str(out, o, cap, kReqHead);
    o = put_str(out, o, cap, "\nversion=");
    o = put_str(out, o, cap, r->ver);
    o = put_str(out, o, cap, "\nslot=");
    tail[0] = (char)('a' + r->slot);
    o = put_str(out, o, cap, tail);
    o = put_str(out, o, cap, "\ntries=");
    tail[0] = (char)('0' + r->tries);
    o = put_str(out, o, cap, tail);
    o = put_str(out, o, cap, "\nid=");
    for (int sh = 60; sh >= 0; sh -= 4) {
        tail[0] = hx[(r->id >> sh) & 15];
        o = put_str(out, o, cap, tail);
    }
    o = put_str(out, o, cap, "\n");
    if (o >= cap) {
        out[cap - 1] = 0;
        return -1;
    }
    out[o] = 0;
    return (long)o;
}

/* ------------------------------------------------------------------ gk3.s1why */

static const char *const kWhy[GK3_S1W_COUNT] = {
    "trial_missing", "trial_exhausted", "trial_nowrite", "trial_load", "trial_returned",
    "no_cur", "cur_load", "cur_returned", "pointer", "scan",
};

const char *gk3_s1why_name(unsigned bit)
{
    return bit < GK3_S1W_COUNT ? kWhy[bit] : NULL;
}

long gk3_s1why_format(uint16_t why, char *out, size_t cap)
{
    size_t o = 0;
    if (!cap)
        return -1;
    for (unsigned b = 0; b < GK3_S1W_COUNT; b++) {
        if (!(why & (1u << b)))
            continue;
        if (o)
            o = put_str(out, o, cap, ",");
        o = put_str(out, o, cap, kWhy[b]);
    }
    if (o >= cap) {
        out[cap - 1] = 0;
        return -1;
    }
    out[o] = 0;
    return (long)o;
}

gk3_err gk3_s1why_parse(const char *s, uint16_t *why)
{
    uint16_t w = 0;
    *why = 0;
    if (!s || !*s)
        return GK3_EINVAL;
    while (*s) {
        size_t n = 0;
        unsigned b;
        bool name = true;
        while (s[n] && s[n] != ',') {
            name = name && ((s[n] >= 'a' && s[n] <= 'z') || dig(s[n]) || s[n] == '_');
            n++;
        }
        /* 空项；或有原因名字符集之外的字节 —— 第二级把原文原样传进 Android 的 cmdline，这样的字节会让
         * gk3_cmdline_android 失败、Android 起不来 */
        if (!n || !name)
            return GK3_EINVAL;
        for (b = 0; b < GK3_S1W_COUNT; b++)
            if (gk3_strnlen(kWhy[b], 32) == n && !gk3_memcmp(kWhy[b], s, n))
                break;
        /* 不认识的项跳过：第一级冻结在先，以后的第一级可能新增原因，旧第二级仍要用上其余几项 */
        if (b < GK3_S1W_COUNT)
            w |= (uint16_t)(1u << b);
        s += n;
        if (*s == ',' && !*++s)
            return GK3_EINVAL;           /* 结尾多一个逗号 */
    }
    *why = w;
    return GK3_OK;
}

/* ------------------------------------------------------------------ 第一级的决定 */

static void cand_add(gk3_s1plan *p, const char *ver, uint8_t kind)
{
    if (p->n >= sizeof(p->c) / sizeof(p->c[0]))
        return;
    ver_copy(p->c[p->n].ver, ver);
    p->c[p->n].kind = kind;
    p->n++;
}

bool gk3_s1_trial_failed(uint8_t *rec, uint32_t reason)
{
    gk3_s2rec s;
    gk3_rec_s2_get(rec, &s);
    if (!s.present || s.trial_state != GK3_S2T_PENDING)
        return false;
    s.trial_state = GK3_S2T_FAILED;
    s.trial_left = 0;
    gk3_rec_s2_put(rec, &s);
    gk3_rec_event_add(rec, GK3_EV_S2_TRIAL_FAILED, s.trial_slot, reason);
    return true;
}

void gk3_s1_decide(uint8_t *rec, bool rec_ok, bool rec_wr, const gk3_s2req *req,
                   bool (*dir_ok)(void *ctx, const char *ver), void *ctx, gk3_s1plan *out)
{
    gk3_s2rec s;
    bool valid;
    const char *tv = NULL;

    gk3_memset(out, 0, sizeof(*out));
    gk3_memset(&s, 0, sizeof(s));
    if (!rec_wr)
        rec_ok = false;                 /* 记录不可写（读不了 misc、或以后的格式）：与读不到记录同样处理 */
    valid = rec_ok;
    if (rec_ok)
        gk3_rec_s2_get(rec, &s);
    /* a) 采纳登记文件 */
    if (req && rec_wr && (!rec_ok || s.req_id != req->id)) {
        if (!rec_ok) {
            gk3_rec_init(rec);          /* 与第二级遇到无效记录时相同 */
            gk3_rec_s2_get(rec, &s);
            valid = true;
        }
        s.req_id = req->id;
        if (gk3_s2_ver_eq(req->ver, s.cur_ver)) {
            trial_clear(&s);            /* 原有进行中或已失败的试启动一并清掉 */
        } else {
            s.trial_state = GK3_S2T_PENDING;
            ver_copy(s.trial_ver, req->ver);
            s.trial_slot = req->slot;
            s.trial_left = req->tries < GK3_S2_TRIES_MAX ? req->tries : (uint8_t)GK3_S2_TRIES_MAX;
        }
        gk3_rec_s2_put(rec, &s);
        out->rec_write = true;
    }
    /* b、c 只在记录有效（原本有效，或刚重建）时读版本块；否则按版本块为空处理 */
    if (!valid)
        gk3_memset(&s, 0, sizeof(s));
    if (s.trial_state == GK3_S2T_PENDING) {
        if (!s.trial_ver[0] || !dir_ok || !dir_ok(ctx, s.trial_ver)) {
            gk3_s1_trial_failed(rec, GK3_S2F_MISSING);
            out->rec_write = true;
            out->why |= GK3_S1W_TRIAL_MISSING;
        } else if (s.trial_left == 0) {
            gk3_s1_trial_failed(rec, GK3_S2F_EXHAUSTED);
            out->rec_write = true;
            out->why |= GK3_S1W_TRIAL_EXHAUSTED;
        } else {
            s.trial_left--;
            gk3_rec_s2_put(rec, &s);
            out->rec_write = true;
            cand_add(out, s.trial_ver, GK3_S1C_TRIAL);
            tv = s.trial_ver;
        }
    }
    if (s.cur_ver[0]) {
        if (!gk3_s2_ver_eq(s.cur_ver, tv))
            cand_add(out, s.cur_ver, GK3_S1C_CUR);
    } else {
        out->why |= GK3_S1W_NO_CUR;
    }
}

bool gk3_s1_plan_nowrite(gk3_s1plan *p)
{
    for (unsigned i = 0; i < p->n; i++) {
        if (p->c[i].kind != GK3_S1C_TRIAL)
            continue;
        for (unsigned k = i; k + 1 < p->n; k++) {
            ver_copy(p->c[k].ver, p->c[k + 1].ver);
            p->c[k].kind = p->c[k + 1].kind;
        }
        p->n--;
        gk3_memset(&p->c[p->n], 0, sizeof(p->c[p->n]));
        p->why |= GK3_S1W_TRIAL_NOWRITE;
        return true;
    }
    return false;
}

bool gk3_s1_scan_skip(const uint8_t *rec, bool rec_ok, const gk3_s2req *req, const char *ver)
{
    gk3_s2rec s;
    gk3_memset(&s, 0, sizeof(s));
    if (rec_ok)
        gk3_rec_s2_get(rec, &s);
    if ((s.trial_state == GK3_S2T_PENDING || s.trial_state == GK3_S2T_FAILED) && gk3_s2_ver_eq(ver, s.trial_ver))
        return true;
    if (req && (!rec_ok || s.req_id != req->id) && gk3_s2_ver_eq(ver, req->ver))
        return true;
    return false;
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

long gk3_s1_loadopts(const uint16_t *in, size_t in_chars, const char *s1ver, const char *ver, bool trial,
                     uint16_t why, uint16_t *out, size_t out_chars)
{
    static const char *const ours[] = {"gk3.s1=", "gk3.s1abi=", "gk3.ver=", "gk3.trial=", "gk3.s1why="};
    char w[200];
    size_t o = 0, n = 0;
    if (!out || !out_chars || !gk3_s2_ver_ok(s1ver) || !gk3_s2_ver_ok(ver))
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
    o = put16(out, o, out_chars, s1ver);
    o = put16(out, o, out_chars, " gk3.s1abi=");
    w[0] = (char)('0' + GK3_S1_ABI);
    w[1] = 0;
    o = put16(out, o, out_chars, w);
    o = put16(out, o, out_chars, " gk3.ver=");
    o = put16(out, o, out_chars, ver);
    o = put16(out, o, out_chars, trial ? " gk3.trial=1" : " gk3.trial=0");
    if (why) {
        if (gk3_s1why_format(why, w, sizeof(w)) < 0)
            return -1;
        o = put16(out, o, out_chars, " gk3.s1why=");
        o = put16(out, o, out_chars, w);
    }
    if (o >= out_chars) {
        out[out_chars - 1] = 0;
        return -1;
    }
    out[o] = 0;
    return (long)o;
}
