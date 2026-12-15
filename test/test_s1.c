/* 两级加载（core/src/s1.c）：第二级的标记检查、第一级的选槽（扣与不扣）、mark_attempt、第一级交给第二级的
 * LoadOptions 与第二级对它的解析（往返与各种不合规）、版本串规则、GK3 记录里剩下的 last_slot 与停用字段的清零。 */
#include "t.h"

/* ------------------------------------------------------------------ 造一个最小的 aarch64 EFI application PE */

static size_t mkpe(uint8_t *p, size_t cap, uint16_t machine, uint16_t magic, uint16_t subsys, const char *tail,
                   size_t tail_len)
{
    const size_t pe = 0x80, opt = pe + 24;
    memset(p, 0, cap);
    p[0] = 'M';
    p[1] = 'Z';
    gk3_put_le32(p + 0x3c, (uint32_t)pe);
    memcpy(p + pe, "PE\0\0", 4);
    gk3_put_le16(p + pe + 4, machine);
    gk3_put_le16(p + pe + 4 + 16, 240);         /* SizeOfOptionalHeader */
    gk3_put_le16(p + opt, magic);
    gk3_put_le16(p + opt + 68, subsys);
    size_t at = 0x400;
    if (tail) {
        memcpy(p + at, tail, tail_len);
        at += tail_len;
    }
    return at + 16 <= cap ? at + 16 : cap;
}

static void t_img(void)
{
    static uint8_t p[8192];
    char ver[64];
    const char m[] = GK3_S2_MARKER "0.5.0-3-gabc";
    size_t n = mkpe(p, sizeof(p), 0xAA64, 0x20B, 10, m, sizeof(m));       /* 含结尾 NUL */
    CHECK_EQ(gk3_s2img_check(p, n, ver), GK3_OK);
    CHECK_STR(ver, "0.5.0-3-gabc");
    CHECK_EQ(gk3_s2img_check(p, n, NULL), GK3_OK);

    n = mkpe(p, sizeof(p), 0x8664, 0x20B, 10, m, sizeof(m));
    CHECK_EQ(gk3_s2img_check(p, n, ver), GK3_EINVAL);                     /* x86-64 */
    CHECK(ver[0] == 0, "失败时 ver 为空串");
    n = mkpe(p, sizeof(p), 0xAA64, 0x10B, 10, m, sizeof(m));
    CHECK_EQ(gk3_s2img_check(p, n, ver), GK3_EINVAL);                     /* PE32 */
    n = mkpe(p, sizeof(p), 0xAA64, 0x20B, 11, m, sizeof(m));
    CHECK_EQ(gk3_s2img_check(p, n, ver), GK3_EINVAL);                     /* boot service driver */
    n = mkpe(p, sizeof(p), 0xAA64, 0x20B, 10, NULL, 0);
    CHECK_EQ(gk3_s2img_check(p, n, ver), GK3_ENOENT);                     /* 没有标记 */
    {
        const char old[] = "gk3boot-second s1abi=1 0.4.0";                 /* 认得的第一级 ABI 不同 */
        n = mkpe(p, sizeof(p), 0xAA64, 0x20B, 10, old, sizeof(old));
        CHECK_EQ(gk3_s2img_check(p, n, ver), GK3_ENOENT);
    }
    {
        const char bad[] = GK3_S2_MARKER "a/b";                             /* 版本串不合规 */
        n = mkpe(p, sizeof(p), 0xAA64, 0x20B, 10, bad, sizeof(bad));
        CHECK_EQ(gk3_s2img_check(p, n, ver), GK3_ENOENT);
    }
    {
        /* 第一处不合规、第二处合规：取第二处 */
        char two[160];
        size_t a = (size_t)snprintf(two, sizeof(two), "%s", GK3_S2_MARKER "x y") + 1;
        size_t b = (size_t)snprintf(two + a, sizeof(two) - a, "%s", GK3_S2_MARKER "1.2") + 1;
        n = mkpe(p, sizeof(p), 0xAA64, 0x20B, 10, two, a + b);
        CHECK_EQ(gk3_s2img_check(p, n, ver), GK3_OK);
        CHECK_STR(ver, "1.2");
    }
    {
        /* 标记与版本串在缓冲区末尾、没有 NUL：不算 */
        const char m2[] = GK3_S2_MARKER "1.0";
        n = mkpe(p, sizeof(p), 0xAA64, 0x20B, 10, m2, sizeof(m2) - 1);
        CHECK_EQ(gk3_s2img_check(p, 0x400 + sizeof(m2) - 1, ver), GK3_ENOENT);
    }
    n = mkpe(p, sizeof(p), 0xAA64, 0x20B, 10, m, sizeof(m));
    p[0] = 'Z';
    CHECK_EQ(gk3_s2img_check(p, n, ver), GK3_EMAGIC);
    p[0] = 'M';
    memcpy(p + 0x80, "PX\0\0", 4);
    CHECK_EQ(gk3_s2img_check(p, n, ver), GK3_EMAGIC);
    memcpy(p + 0x80, "PE\0\0", 4);
    gk3_put_le32(p + 0x3c, (uint32_t)n);                                    /* e_lfanew 越界 */
    CHECK_EQ(gk3_s2img_check(p, n, ver), GK3_EINVAL);
    gk3_put_le32(p + 0x3c, 0xffffffffu);
    CHECK_EQ(gk3_s2img_check(p, n, ver), GK3_EINVAL);
    CHECK_EQ(gk3_s2img_check(p, 0x3f, ver), GK3_EMAGIC);                    /* 太短 */
    CHECK_EQ(gk3_s2img_check(NULL, 0, ver), GK3_EMAGIC);
}

/* ------------------------------------------------------------------ 选槽与 mark_attempt */

static void bcab(uint8_t bc[32], unsigned pa, unsigned ta, bool sa, unsigned pb, unsigned tb, bool sb)
{
    gk3_slot_info s;
    gk3_bcab_init_default(bc, 0, 2);
    memset(&s, 0, sizeof(s));
    s.priority = (uint8_t)pa;
    s.tries = (uint8_t)ta;
    s.successful = sa;
    gk3_bcab_set_slot(bc, 0, &s);
    s.priority = (uint8_t)pb;
    s.tries = (uint8_t)tb;
    s.successful = sb;
    gk3_bcab_set_slot(bc, 1, &s);
    gk3_bcab_update_crc(bc);
}

static void t_select(void)
{
    uint8_t bc[32], ref[32];
    gk3_sel s;
    gk3_slot_info si;

    /* OTA 之后：_b 15/6/未成功，_a 14/1/成功 */
    bcab(bc, 14, 1, true, 15, 6, false);
    memcpy(ref, bc, 32);
    gk3_s1_select(bc, 0, GK3_MERGE_NONE, false, &s);
    CHECK(s.kind == GK3_SEL_BOOT && s.slot == 1 && !s.decremented && s.tries_before == 6 && s.tries_after == 6,
          "不扣：选 _b，不改");
    CHECK_MEM(bc, ref, 32);
    gk3_s1_select(bc, 0, GK3_MERGE_NONE, true, &s);
    gk3_bcab_get_slot(bc, 1, &si);
    CHECK(s.kind == GK3_SEL_BOOT && s.slot == 1 && s.decremented && s.tries_after == 5 && si.tries == 5 &&
          !gk3_bcab_validate(bc), "扣：_b 6 → 5，CRC 对");

    /* 已成功的槽不扣 */
    bcab(bc, 15, 1, true, 14, 1, true);
    memcpy(ref, bc, 32);
    gk3_s1_select(bc, 0, GK3_MERGE_NONE, true, &s);
    CHECK(s.slot == 0 && !s.decremented, "已成功的 _a 不扣");
    CHECK_MEM(bc, ref, 32);

    /* 不扣时与 gk3_select_slot 的种类、槽、回落一致（两槽都不可启动、合并中、BCAB 无效） */
    bcab(bc, 15, 0, false, 14, 0, false);
    gk3_s1_select(bc, 1, GK3_MERGE_NONE, false, &s);
    CHECK(s.kind == GK3_SEL_NOSLOT, "两槽都不可启动");
    bcab(bc, 15, 0, false, 14, 1, true);
    gk3_s1_select(bc, 0, GK3_MERGE_MERGING, false, &s);
    CHECK(s.kind == GK3_SEL_MERGING && s.slot == 0, "合并中、active 不可启动");
    gk3_s1_select(bc, 0, GK3_MERGE_NONE, false, &s);
    CHECK(s.kind == GK3_SEL_BOOT && s.slot == 1 && s.fallback, "不合并时回落到 _b");
    bc[28] ^= 1;
    gk3_s1_select(bc, 1, GK3_MERGE_NONE, true, &s);
    CHECK(s.kind == GK3_SEL_BCAB_INVALID && s.slot == 1 && !s.decremented, "BCAB 无效：按提示槽，不写");

    /* mark_attempt 单独用（第二级在第一级没有扣的那几种情况里） */
    uint8_t b = 0, a = 0;
    bcab(bc, 15, 2, false, 14, 1, true);
    CHECK(gk3_bcab_mark_attempt(bc, 0, &b, &a) && b == 2 && a == 1 && !gk3_bcab_validate(bc), "2 → 1");
    CHECK(gk3_bcab_mark_attempt(bc, 0, &b, &a) && b == 1 && a == 0, "1 → 0");
    memcpy(ref, bc, 32);
    CHECK(!gk3_bcab_mark_attempt(bc, 0, &b, &a) && b == 0 && a == 0, "0：不扣");
    CHECK(!gk3_bcab_mark_attempt(bc, 1, NULL, NULL), "已成功：不扣");
    CHECK(!gk3_bcab_mark_attempt(bc, 4, NULL, NULL), "槽号越界");
    CHECK_MEM(bc, ref, 32);
}

/* refund_attempt：第一级扣过、第二级的按键菜单里没有启动 Android 时还回去 */
static void t_refund(void)
{
    uint8_t bc[32], ref[32];
    uint8_t b = 0, a = 0;
    gk3_slot_info si;

    /* OTA 之后的 _b 15/6：扣一次再还回去，32 字节与扣之前逐字节相同（CRC 也一样） */
    bcab(bc, 14, 1, true, 15, 6, false);
    memcpy(ref, bc, 32);
    CHECK(gk3_bcab_mark_attempt(bc, 1, NULL, NULL), "先扣 6 → 5");
    CHECK(gk3_bcab_refund_attempt(bc, 1, &b, &a) && b == 5 && a == 6 && !gk3_bcab_validate(bc), "还回去 5 → 6，CRC 对");
    CHECK_MEM(bc, ref, 32);

    /* 第一级扣掉的是最后一次（1 → 0，不可启动）：还回去之后又可启动 */
    bcab(bc, 14, 1, true, 15, 1, false);
    memcpy(ref, bc, 32);
    CHECK(gk3_bcab_mark_attempt(bc, 1, NULL, NULL), "1 → 0");
    gk3_bcab_get_slot(bc, 1, &si);
    CHECK(!gk3_slot_bootable(&si), "tries 0、未成功：不可启动");
    CHECK(gk3_bcab_refund_attempt(bc, 1, &b, &a) && b == 0 && a == 1, "0 → 1");
    gk3_bcab_get_slot(bc, 1, &si);
    CHECK(gk3_slot_bootable(&si) && si.priority == 15 && !si.successful, "还回去之后又可启动，其他位不变");
    CHECK_MEM(bc, ref, 32);

    /* 另一槽、reserved 位不动 */
    bcab(bc, 15, 3, false, 14, 1, true);
    bc[12 + 2 * 0 + 1] |= 0x80;                                   /* _a 的 reserved[15] */
    bc[20] = 0x5a;                                                /* reserved1 */
    gk3_bcab_update_crc(bc);
    memcpy(ref, bc, 32);
    CHECK(gk3_bcab_refund_attempt(bc, 0, &b, &a) && b == 3 && a == 4, "3 → 4");
    CHECK((bc[13] & 0x80) && bc[20] == 0x5a && !memcmp(bc + 14, ref + 14, 2), "reserved 位与另一槽不动");
    CHECK(!gk3_bcab_validate(bc), "CRC 对");

    /* 不改的情况：已标成功、已是字段上限 7、槽号越界 */
    bcab(bc, 15, 7, false, 14, 1, true);
    memcpy(ref, bc, 32);
    CHECK(!gk3_bcab_refund_attempt(bc, 0, &b, &a) && b == 7 && a == 7, "7：不加（3 位字段的上限）");
    CHECK(!gk3_bcab_refund_attempt(bc, 1, &b, &a) && b == 1 && a == 1, "已成功：不加");
    CHECK(!gk3_bcab_refund_attempt(bc, 4, NULL, NULL), "槽号越界");
    CHECK_MEM(bc, ref, 32);
}

/* ------------------------------------------------------------------ LoadOptions */

static long opts(const char *in, const gk3_s1info *info, char *out, size_t cap)
{
    uint16_t i16[512], o16[512];
    size_t n = strlen(in);
    for (size_t k = 0; k <= n; k++)
        i16[k] = (uint8_t)in[k];
    long r = gk3_s1_loadopts(in[0] ? i16 : NULL, in[0] ? n + 1 : 0, info, o16, cap < 512 ? cap : 512);
    if (r < 0)
        return r;
    for (long k = 0; k <= r; k++)
        out[k] = (char)o16[k];
    return r;
}

static void info_set(gk3_s1info *i, const char *ver, unsigned slot, gk3_s1sel sel, bool tried)
{
    memset(i, 0, sizeof(*i));
    snprintf(i->s1ver, sizeof(i->s1ver), "%s", ver);
    i->slot = slot;
    i->sel = sel;
    i->tried = tried;
}

static void t_opts(void)
{
    gk3_s1info in, got;
    char out[600];
    info_set(&in, "0.5.0", 1, GK3_S1SEL_BOOT, true);
    CHECK_EQ(opts("", &in, out, sizeof(out)), (long)strlen("gk3.s1=0.5.0 gk3.s1abi=2 gk3.s1slot=b gk3.s1sel=boot gk3.s1tried=1"));
    CHECK_STR(out, "gk3.s1=0.5.0 gk3.s1abi=2 gk3.s1slot=b gk3.s1sel=boot gk3.s1tried=1");
    CHECK_EQ(gk3_s1_parse(out, &got), GK3_OK);
    CHECK(!strcmp(got.s1ver, "0.5.0") && got.slot == 1 && got.sel == GK3_S1SEL_BOOT && got.tried && !got.n_bad,
          "往返");

    /* 外层的词保留、顺序不变；第一级自己的键与 ABI 1 的键去掉（含 gk3.s1why），制表符与多个空格合成一个 */
    in.n_bad = 2;
    in.bad[0].slot = 1;
    in.bad[0].why = GK3_BOOTC_NO_S2;
    in.bad[1].slot = 0;
    in.bad[1].why = GK3_BOOTC_S2_RETURNED;
    in.tried = false;
    in.slot = 0;
    in.sel = GK3_S1SEL_BOOT;
    CHECK(opts("  gk3.dispatch=1\tgk3.s1=old gk3.s1abi=1 gk3.ver=0.4.0 gk3.trial=1 gk3.s1why=no_cur gk3.s1slot=b "
               "gk3.s1bad=a6   gk3.touchmap=3 ", &in, out, sizeof(out)) > 0, "外层选项");
    CHECK_STR(out, "gk3.dispatch=1 gk3.touchmap=3 gk3.s1=0.5.0 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0 "
                   "gk3.s1bad=b6,a8");
    CHECK_EQ(gk3_s1_parse(out, &got), GK3_OK);
    CHECK(got.slot == 0 && !got.tried && got.n_bad == 2 && got.bad[0].slot == 1 && got.bad[0].why == 6 &&
          got.bad[1].slot == 0 && got.bad[1].why == 8, "gk3.s1bad 往返");

    {
        int bad_before = t_fail;
        for (unsigned k = 0; k < GK3_S1SEL_COUNT; k++) {
            char want[40];
            info_set(&in, "1", k & 1, (gk3_s1sel)k, false);
            snprintf(want, sizeof(want), "gk3.s1sel=%s ", gk3_s1sel_name((gk3_s1sel)k));
            CHECKQ(opts("", &in, out, sizeof(out)) > 0 && strstr(out, want) && gk3_s1_parse(out, &got) == GK3_OK &&
                       got.sel == (gk3_s1sel)k && got.slot == (k & 1),
                   "种类 %u 往返：%s", k, out);
        }
        CHECK(t_fail == bad_before, "五种种类往返");
    }

    /* 构造时不合规 */
    info_set(&in, "a b", 0, GK3_S1SEL_BOOT, false);
    CHECK_EQ(opts("", &in, out, sizeof(out)), -1);
    info_set(&in, "1", 2, GK3_S1SEL_BOOT, false);
    CHECK_EQ(opts("", &in, out, sizeof(out)), -1);
    info_set(&in, "1", 0, GK3_S1SEL_COUNT, false);
    CHECK_EQ(opts("", &in, out, sizeof(out)), -1);
    info_set(&in, "1", 0, GK3_S1SEL_BOOT, false);
    in.n_bad = 1;
    in.bad[0].why = GK3_BOOTC_DTB;                                          /* 第一级只报 6–8 */
    CHECK_EQ(opts("", &in, out, sizeof(out)), -1);
    in.n_bad = GK3_S1_BAD_MAX + 1;
    CHECK_EQ(opts("", &in, out, sizeof(out)), -1);
    info_set(&in, "1", 0, GK3_S1SEL_BOOT, false);
    {
        uint16_t o16[20];
        CHECK_EQ(gk3_s1_loadopts(NULL, 0, &in, o16, 20), -1);              /* 放不下 */
        CHECK(o16[19] == 0, "放不下时仍以 NUL 结尾");
    }

    /* 第二级的解析 */
    CHECK_EQ(gk3_s1_parse("gk3.dispatch=1", &got), GK3_ENOENT);
    CHECK_EQ(gk3_s1_parse("", &got), GK3_ENOENT);
    CHECK_EQ(gk3_s1_parse(NULL, &got), GK3_ENOENT);
    static const char *const bad[] = {
        "gk3.s1=a/b gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0",
        "gk3.s1=1 gk3.s1abi=1 gk3.ver=1 gk3.trial=0",                          /* ABI 1 */
        "gk3.s1=1 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0",                  /* 没有 ABI */
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=c gk3.s1sel=boot gk3.s1tried=0",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=_a gk3.s1sel=boot gk3.s1tried=0",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1sel=boot gk3.s1tried=0",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=win gk3.s1tried=0",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=2",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=noslot gk3.s1tried=1",    /* 只为选出的槽扣 */
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0 gk3.s1bad=",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0 gk3.s1bad=a",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0 gk3.s1bad=a5",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0 gk3.s1bad=a9",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0 gk3.s1bad=c6",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0 gk3.s1bad=a6,",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0 gk3.s1bad=a6;b6",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0 gk3.s1bad=a6,b6,a7,b7,a8",
        "gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0 gk3.s1bad=a6,b6,a7,b7,a8,b8,a6,b6",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        CHECK_EQ(gk3_s1_parse(bad[i], &got), GK3_EINVAL);
    {
        char v64[200];
        snprintf(v64, sizeof(v64), "gk3.s1=%064d gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0", 1);
        CHECK_EQ(gk3_s1_parse(v64, &got), GK3_EINVAL);                     /* 版本串 64 个字符 */
    }
    CHECK_EQ(gk3_s1_parse("x gk3.s1=1\tgk3.s1abi=2  gk3.s1slot=b gk3.s1sel=forced gk3.s1tried=0 y", &got), GK3_OK);
    CHECK(got.slot == 1 && got.sel == GK3_S1SEL_FORCED, "词之间可以是制表符或多个空格");
    CHECK_EQ(gk3_s1_parse("gk3.s1=1 gk3.s1abi=2 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=0 gk3.s1bad=a6,b6,a7,b7", &got),
             GK3_OK);
    CHECK_EQ(got.n_bad, GK3_S1_BAD_MAX);
    CHECK_STR(gk3_s1sel_name(GK3_S1SEL_COUNT), "?");
}

/* ------------------------------------------------------------------ 版本串、last_slot、停用字段 */

static void t_rec(void)
{
    static const char *const good[] = {"0.5.0", "v1", "0.4.0-rc.3", "a_b+c-d.e", "current", "trial", "x.new"};
    static const char *const badv[] = {"", ".", "..", "a/b", "a b", "ä"};
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++)
        CHECK(gk3_s2_ver_ok(good[i]), "合规：\"%s\"", good[i]);
    for (size_t i = 0; i < sizeof(badv) / sizeof(badv[0]); i++)
        CHECK(!gk3_s2_ver_ok(badv[i]), "不合规：\"%s\"", badv[i]);
    CHECK(!gk3_s2_ver_ok(NULL), "NULL");
    {
        char v[80];
        memset(v, 'a', 63);
        v[63] = 0;
        CHECK(gk3_s2_ver_ok(v), "63 个字符");
        v[63] = 'a';
        v[64] = 0;
        CHECK(!gk3_s2_ver_ok(v), "64 个字符");
    }

    uint8_t rec[GK3_REC_SIZE];
    gk3_rec_init(rec);
    CHECK_EQ(gk3_rec_last_slot(rec), 0);
    gk3_rec_set_last_slot(rec, 2);
    CHECK(gk3_le32(rec + 384) == GK3_S2_MAGIC && rec[388] == 1 && rec[528] == 2 && gk3_rec_last_slot(rec) == 2,
          "空块上写：magic、layout 1、last_slot");
    rec[388] = 3;
    gk3_rec_set_last_slot(rec, 1);
    CHECK(rec[388] == 3 && gk3_rec_last_slot(rec) == 1, "块已在：保留 layout");
    gk3_rec_set_last_slot(rec, 7);
    CHECK_EQ(rec[528], 0);
    rec[528] = 9;
    CHECK_EQ(gk3_rec_last_slot(rec), 0);
    rec[528] = 1;
    rec[384] ^= 1;
    CHECK_EQ(gk3_rec_last_slot(rec), 0);                                   /* magic 不对：整块视为空 */
    rec[384] ^= 1;

    /* 停用字段：389–527 清零，magic、layout、last_slot 与块后字节不动 */
    memset(rec + 389, 0x5a, 528 - 389);
    rec[529] = 0x77;
    gk3_rec_clear_retired(rec);
    bool zero = true;
    for (unsigned i = 389; i < 528; i++)
        zero = zero && rec[i] == 0;
    CHECK(zero && gk3_le32(rec + 384) == GK3_S2_MAGIC && rec[388] == 3 && rec[528] == 1 && rec[529] == 0x77,
          "clear_retired 只清 389–527");

    /* 安装器的初始状态：没有版本块 */
    uint8_t head[GK3_MISC_INIT_HEAD_SIZE];
    CHECK_EQ(gk3_misc_build_install(head, rec, 1), GK3_OK);
    CHECK(gk3_le32(rec + 384) == 0 && gk3_rec_last_slot(rec) == 0 && gk3_rec_migrated(rec), "安装器：没有版本块、已迁移");
    CHECK_EQ(gk3_misc_build_install(head, rec, 2), GK3_EINVAL);
}

/* 词以单个空格重新相连（去掉首尾与重复的空格） */
static void words(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (const char *p = in; *p && o + 1 < cap; p++)
        if (*p != ' ' || (o && out[o - 1] != ' '))
            out[o++] = *p;
    if (o && out[o - 1] == ' ')
        o--;
    out[o] = 0;
}

/* 第一级读外层选项（gk3_s1_opts_ascii）：制表符与空格同样是分隔符，与 gk3_s1_loadopts 转交给第二级的词一致 */
static void t_opts_ascii(void)
{
    static const char *const in[] = {
        "gk3.dispatch=1\tgk3.observe=1",
        "\tgk3.slot=b\t\tgk3.hint=a ",
        "gk3.menupick=poweroff gk3.pad=x\tgk3.observe=2\t",
        "gk3.observe=1",
    };
    uint16_t i16[256];
    char a[256], w[256], fwd[600];
    gk3_s1info info;
    info_set(&info, "0.5.0", 0, GK3_S1SEL_BOOT, false);
    for (size_t k = 0; k < sizeof(in) / sizeof(in[0]); k++) {
        size_t n = strlen(in[k]);
        for (size_t j = 0; j <= n; j++)
            i16[j] = (uint8_t)in[k][j];
        gk3_s1_opts_ascii(i16, n + 1, a, sizeof(a));
        CHECK(strlen(a) == n && !strchr(a, '\t'), "第 %zu 条：长度不变、没有制表符：\"%s\"", k, a);
        /* 第二级收到的外层词（" gk3.s1=" 之前）与第一级看到的词逐字相同 */
        CHECK(opts(in[k], &info, fwd, sizeof(fwd)) > 0, "第 %zu 条转交", k);
        char *cut = strstr(fwd, "gk3.s1=");
        if (cut)
            *cut = 0;
        words(a, w, sizeof(w));
        words(fwd, fwd, sizeof(fwd));
        CHECK(!strcmp(w, fwd), "第 %zu 条：第一级看到 \"%s\"，第二级收到 \"%s\"", k, w, fwd);
    }
    gk3_s1_opts_ascii(i16, 0, a, sizeof(a));
    CHECK_STR(a, "");
    {
        const uint16_t odd[] = {'g', '\n', 0x00e9, '\t', 0x7f, 'x', 0, 'y'};
        gk3_s1_opts_ascii(odd, 8, a, sizeof(a));
        CHECK_STR(a, "g?? ?x");                               /* 遇 NUL 停 */
        gk3_s1_opts_ascii(odd, 4, a, sizeof(a));
        CHECK_STR(a, "g?? ");                                 /* 最多 in_chars 个 */
        gk3_s1_opts_ascii(odd, 8, a, 3);
        CHECK_STR(a, "g?");                                   /* 放不下：截断、NUL 结尾 */
    }
    gk3_s1_opts_ascii(NULL, 5, a, sizeof(a));
    CHECK_STR(a, "");
    a[0] = 'z';
    gk3_s1_opts_ascii(i16, 5, a, 0);
    CHECK_EQ(a[0], 'z');                                      /* cap 0：不写 */
}

void test_s1(void)
{
    t_img();
    t_select();
    t_refund();
    t_opts();
    t_opts_ascii();
    t_rec();
}
