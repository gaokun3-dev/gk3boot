/* 两级加载（core/src/s2.c）：GK3 记录的第二级版本块（字节位置、golden CRC、layout 保留、块后字节不动）、版本串规则与
 * 排序、登记文件解析、第一级的决定（全部分支）、标失败、目录扫描的排除规则、gk3.s1why 与交给第二级的 LoadOptions。
 * golden CRC 用 Python zlib 独立算。 */
#include "t.h"

/* ------------------------------------------------------------------ 测试辅助 */

/* 假的 ESP：哪些版本目录里有非空的 gk3boot.efi */
static const char *g_dirs[8];
static unsigned g_dir_calls;

static bool dir_ok(void *ctx, const char *ver)
{
    (void)ctx;
    g_dir_calls++;
    for (unsigned i = 0; i < sizeof(g_dirs) / sizeof(g_dirs[0]) && g_dirs[i]; i++)
        if (!strcmp(g_dirs[i], ver))
            return true;
    return false;
}

static void dirs(const char *a, const char *b, const char *c)
{
    memset(g_dirs, 0, sizeof(g_dirs));
    g_dirs[0] = a;
    g_dirs[1] = b;
    g_dirs[2] = c;
}

static void s2_set(uint8_t *rec, gk3_s2t st, uint8_t left, uint8_t slot, uint64_t id, const char *tv, const char *cv)
{
    gk3_s2rec s;
    memset(&s, 0, sizeof(s));
    s.trial_state = st;
    s.trial_left = left;
    s.trial_slot = slot;
    s.req_id = id;
    snprintf(s.trial_ver, sizeof(s.trial_ver), "%s", tv);
    snprintf(s.cur_ver, sizeof(s.cur_ver), "%s", cv);
    gk3_rec_s2_put(rec, &s);
    gk3_rec_seal(rec);
}

static void req_set(gk3_s2req *r, const char *ver, unsigned slot, unsigned tries, uint64_t id)
{
    memset(r, 0, sizeof(*r));
    snprintf(r->ver, sizeof(r->ver), "%s", ver);
    r->slot = (uint8_t)slot;
    r->tries = (uint8_t)tries;
    r->id = id;
}

static uint32_t nev(const uint8_t *rec, gk3_event *last)
{
    gk3_event ev[GK3_EV_N];
    uint32_t n = gk3_rec_events(rec, ev, GK3_EV_N);
    if (n && last)
        *last = ev[n - 1];
    return n;
}

static gk3_err parse_str(const char *s, gk3_s2req *r)
{
    return gk3_s2req_parse((const uint8_t *)s, strlen(s), r);
}

/* ASCII → UCS-2（测试 LoadOptions 用） */
static size_t u16(const char *s, uint16_t *out)
{
    size_t n = 0;
    for (; s[n]; n++)
        out[n] = (uint8_t)s[n];
    out[n] = 0;
    return n;
}

static bool u16_eq(const uint16_t *a, const char *s)
{
    size_t i = 0;
    for (; s[i]; i++)
        if (a[i] != (uint8_t)s[i])
            return false;
    return a[i] == 0;
}

static void u16_print(const char *label, const uint16_t *a)
{
    fprintf(stderr, "%s\"", label);
    for (size_t i = 0; a[i]; i++)
        fputc(a[i] < 0x80 ? (int)a[i] : '?', stderr);
    fprintf(stderr, "\"\n");
}

/* ------------------------------------------------------------------ 版本块 */

static void t_block(void)
{
    uint8_t rec[GK3_REC_SIZE], z[GK3_REC_SIZE];
    gk3_s2rec s, g;

    gk3_rec_init(rec);
    gk3_rec_s2_get(rec, &g);
    memset(&s, 0, sizeof(s));
    CHECK(!g.present && !memcmp(&g, &s, sizeof(s)), "空记录：版本块不在、out 全零");

    /* golden：字节位置与 CRC（Python：magic GK3V @384、layout 1、state 1、left 3、slot 1、req_id、两个版本串、last_slot 2） */
    memset(&s, 0, sizeof(s));
    s.present = false;           /* put 不看它 */
    s.trial_state = GK3_S2T_PENDING;
    s.trial_left = 3;
    s.trial_slot = 1;
    s.req_id = 0x0123456789abcdefull;
    strcpy(s.trial_ver, "0.4.0");
    strcpy(s.cur_ver, "0.3.0-5-gabc");
    s.last_slot = 2;
    gk3_rec_s2_put(rec, &s);
    gk3_rec_seal(rec);
    CHECK_EQ(gk3_rec_validate(rec), GK3_OK);
    {
        static const uint8_t head[] = {0x47, 0x4b, 0x33, 0x56, 1, 1, 3, 1, 0xef, 0xcd, 0xab, 0x89, 0x67, 0x45, 0x23, 0x01};
        CHECK_MEM(rec + 384, head, sizeof(head));
    }
    CHECK(!memcmp(rec + 400, "0.4.0", 6) && gk3_is_zero(rec + 405, 59), "trial_ver @400，NUL 补齐到 64 字节");
    CHECK(!memcmp(rec + 464, "0.3.0-5-gabc", 13) && gk3_is_zero(rec + 476, 52), "cur_ver @464，NUL 补齐");
    CHECK_EQ(rec[528], 2);
    CHECK_EQ(gk3_le32(rec + 2044), 0x70a61848);
    gk3_rec_init(z);
    {
        bool same = true;
        for (unsigned i = 0; i < 2044; i++)
            if ((i < 384 || i > 528) && rec[i] != z[i])
                same = false;
        CHECK(same, "版本块只占 384–528，别的字节与空记录相同");
    }
    gk3_rec_s2_get(rec, &g);
    CHECK(g.present && g.trial_state == GK3_S2T_PENDING && g.trial_left == 3 && g.trial_slot == 1 &&
          g.req_id == 0x0123456789abcdefull && !strcmp(g.trial_ver, "0.4.0") && !strcmp(g.cur_ver, "0.3.0-5-gabc") &&
          g.last_slot == 2, "读回");

    /* 读：不认识的值归一 */
    rec[389] = 7;
    rec[390] = 9;
    rec[391] = 5;
    rec[528] = 3;
    gk3_rec_s2_get(rec, &g);
    CHECK(g.trial_state == GK3_S2T_NONE && g.trial_left == 7 && g.trial_slot == 0xff && g.last_slot == 0,
          "trial_state 7 → 0、trial_left 9 → 7、trial_slot 5 → 0xFF、last_slot 3 → 0");
    rec[391] = 0xff;
    gk3_rec_s2_get(rec, &g);
    CHECK_EQ(g.trial_slot, 0xff);
    /* 不合规的版本串按空串 */
    memset(rec + 400, 'x', 64);                              /* 64 个字符、没有 NUL */
    memcpy(rec + 464, "Current\0", 8);                       /* 保留名（不分大小写） */
    gk3_rec_s2_get(rec, &g);
    CHECK(g.present && !g.trial_ver[0] && !g.cur_ver[0], "没有 NUL 的 64 字节、保留名 → 空串");
    memcpy(rec + 464, "a b\0", 4);
    gk3_rec_s2_get(rec, &g);
    CHECK(!g.cur_ver[0], "含空格 → 空串");
    /* magic 不对 / layout 0：整块视为空 */
    rec[384] ^= 1;
    gk3_rec_s2_get(rec, &g);
    CHECK(!g.present && !g.cur_ver[0] && !g.req_id, "magic 不对 → 空");
    rec[384] ^= 1;
    rec[388] = 0;
    gk3_rec_s2_get(rec, &g);
    CHECK(!g.present, "layout 0 → 空");

    /* put：块为空时写 magic 与 layout 1；不合规的串写成空 */
    gk3_rec_init(rec);
    memset(&s, 0, sizeof(s));
    strcpy(s.cur_ver, "probe");
    strcpy(s.trial_ver, "1.0");
    s.trial_state = (gk3_s2t)9;
    s.trial_left = 200;
    s.trial_slot = 7;
    s.last_slot = 9;
    gk3_rec_s2_put(rec, &s);
    CHECK(gk3_le32(rec + 384) == GK3_S2_MAGIC && rec[388] == 1, "空块上写：magic 与 layout 1");
    CHECK(gk3_is_zero(rec + 464, 64) && !memcmp(rec + 400, "1.0", 4), "保留名不写进 cur_ver");
    CHECK(rec[389] == 0 && rec[390] == 7 && rec[391] == 0xff && rec[528] == 0, "越界的值归一后写");

    /* layout 2（以后的版本）：写回后 layout 与块后的字节都不变 */
    gk3_rec_init(rec);
    gk3_put_le32(rec + 384, GK3_S2_MAGIC);
    rec[388] = 2;
    for (unsigned i = 529; i < 1024; i++)
        rec[i] = (uint8_t)(0xa0 + (i & 15));
    for (unsigned i = 362; i < 384; i++)
        rec[i] = 0x5c;
    memcpy(z, rec, sizeof(z));
    gk3_rec_s2_get(rec, &g);
    CHECK(g.present, "layout 2 也算在（读者只要求 ≥1）");
    strcpy(g.cur_ver, "0.9.1");
    gk3_rec_s2_put(rec, &g);
    CHECK_EQ(rec[388], 2);
    CHECK(!memcmp(rec + 529, z + 529, 1024 - 529) && !memcmp(rec + 362, z + 362, 22),
          "layout 2 的块：529–1023 与 362–383 一个字节没动");
    CHECK(!memcmp(rec + 464, "0.9.1", 6), "本版认识的字段照写");
}

/* ------------------------------------------------------------------ 版本串 */

static void t_ver(void)
{
    static const char *const good[] = {"0.4.0", "0.3.0-4-g9bc25fc41c8b", "0.4.0-rc.1", "a", "V_1+x", "0.4.0.dirty",
                                       "new", "x.newer", "logs", "probe2", "gk3boot.efi2",
                                       "123456789012345678901234567890123456789012345678901234567890123"};
    static const char *const bad[] = {"", ".", "..", "gk3boot.efi", "GK3BOOT.EFI", "current", "Current", "trial",
                                      "TRIAL", "log", "LOG", "probe", "Probe", "x.new", "0.4.0.NEW", ".new", "a b",
                                      "a/b", "a\\b", "ä", "a,b", "a=b", "a:b", "a*",
                                      "1234567890123456789012345678901234567890123456789012345678901234"};
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++)
        CHECK(gk3_s2_ver_ok(good[i]), "合规：\"%s\"", good[i]);
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        CHECK(!gk3_s2_ver_ok(bad[i]), "不合规：\"%s\"", bad[i]);
    CHECK(!gk3_s2_ver_ok(NULL), "NULL");

    /* 排序：数字段按数值比，其余按字节；只有相同的串才相等 */
    CHECK(gk3_s2_ver_cmp("0.10.0", "0.9.0") > 0, "0.10.0 > 0.9.0");
    CHECK(gk3_s2_ver_cmp("0.4.0", "0.4.0") == 0, "相同");
    CHECK(gk3_s2_ver_cmp("0.4.0", "0.4.0-1-gabc") < 0, "前缀较短者小");
    CHECK(gk3_s2_ver_cmp("0.3.0-12-gaaa", "0.3.0-4-gfff") > 0, "提交数 12 > 4");
    CHECK(gk3_s2_ver_cmp("1.0", "01.0") != 0 && gk3_s2_ver_cmp("1.0", "01.0") == -gk3_s2_ver_cmp("01.0", "1.0"),
          "只差前导零：不相等、反对称");
    CHECK(gk3_s2_ver_cmp("0.4.0a", "0.4.0b") < 0 && gk3_s2_ver_cmp("A", "a") < 0, "非数字按字节");
    CHECK(gk3_s2_ver_cmp("2", "10") < 0 && gk3_s2_ver_cmp("x2y", "x10y") < 0, "数值比");
    CHECK(gk3_s2_ver_cmp("1.0", "1-0") > 0, "'.' 0x2e > '-' 0x2d");
    CHECK(gk3_s2_ver_cmp("18446744073709551616", "18446744073709551615") > 0, "超出 u64 的数字段照样按位比");
    {
        /* 一组版本按降序排（目录扫描的顺序）：插入排序 */
        const char *v[] = {"0.3.0", "0.10.0", "0.4.0-rc.1", "0.4.0", "0.9.9", "0.4.0-2-gaaa", "0.4.0-10-gbbb"};
        const char *want[] = {"0.10.0", "0.9.9", "0.4.0-rc.1", "0.4.0-10-gbbb", "0.4.0-2-gaaa", "0.4.0", "0.3.0"};
        size_t n = sizeof(v) / sizeof(v[0]);
        bool same = true;
        for (size_t i = 1; i < n; i++)
            for (size_t j = i; j > 0 && gk3_s2_ver_cmp(v[j - 1], v[j]) < 0; j--) {
                const char *t = v[j];
                v[j] = v[j - 1];
                v[j - 1] = t;
            }
        for (size_t i = 0; i < n; i++)
            same = same && !strcmp(v[i], want[i]);
        CHECK(same, "降序：0.10.0 0.9.9 0.4.0-rc.1 0.4.0-10-gbbb 0.4.0-2-gaaa 0.4.0 0.3.0");
    }
    CHECK(gk3_s2_ver_eq("0.4.0", "0.4.0") && gk3_s2_ver_eq("V1", "v1"), "同一目录：不分大小写");
    CHECK(!gk3_s2_ver_eq("", "") && !gk3_s2_ver_eq(NULL, "a") && !gk3_s2_ver_eq("a", NULL) && !gk3_s2_ver_eq("a", "b"),
          "空串、NULL 不等于任何串");
}

/* ------------------------------------------------------------------ 登记文件 */

static void t_req(void)
{
    gk3_s2req r, f;
    char buf[300];
    static const char ok[] = "GK3TRIAL 1\nversion=0.4.0\nslot=b\ntries=3\nid=0123456789abcdef\n";

    CHECK_EQ(parse_str(ok, &r), GK3_OK);
    CHECK(!strcmp(r.ver, "0.4.0") && r.slot == 1 && r.tries == 3 && r.id == 0x0123456789abcdefull, "正例");
    CHECK_EQ(parse_str("GK3TRIAL 1\nid=00000000000000a1\nfoo=bar\nslot=a\n\nx\ntries=7\nversion=V_2", &r), GK3_OK);
    CHECK(!strcmp(r.ver, "V_2") && r.slot == 0 && r.tries == 7 && r.id == 0xa1,
          "键的顺序不限、不认识的键与空行忽略、最后一行可以不带换行");
    /* 格式化：与 postinstall 写的字节相同 */
    req_set(&f, "0.4.0", 1, 3, 0x0123456789abcdefull);
    CHECK_EQ(gk3_s2req_format(&f, buf, sizeof(buf)), (long)strlen(ok));
    CHECK_STR(buf, ok);
    CHECK_EQ(gk3_s2req_format(&f, buf, strlen(ok)), -1);              /* 放不下（差结尾 NUL） */
    req_set(&f, "x", 0, 1, 1);
    CHECK(gk3_s2req_format(&f, buf, sizeof(buf)) > 0 && parse_str(buf, &r) == GK3_OK && r.id == 1 && r.tries == 1 &&
          r.slot == 0, "id=0000000000000001 往返");
    req_set(&f, "trial", 0, 1, 1);
    CHECK_EQ(gk3_s2req_format(&f, buf, sizeof(buf)), -1);
    req_set(&f, "x", 0, 8, 1);
    CHECK_EQ(gk3_s2req_format(&f, buf, sizeof(buf)), -1);
    req_set(&f, "x", 0, 1, 0);
    CHECK_EQ(gk3_s2req_format(&f, buf, sizeof(buf)), -1);

    static const char *const bad[] = {
        "",
        "GK3TRIAL 1",                                                      /* 没有换行、也没有键 */
        "GK3TRIAL 2\nversion=0.4.0\nslot=b\ntries=3\nid=0123456789abcdef\n",
        "gk3trial 1\nversion=0.4.0\nslot=b\ntries=3\nid=0123456789abcdef\n",
        "GK3TRIAL 1 \nversion=0.4.0\nslot=b\ntries=3\nid=0123456789abcdef\n",
        "GK3TRIAL 1\r\nversion=0.4.0\r\nslot=b\r\ntries=3\r\nid=0123456789abcdef\r\n",   /* CRLF */
        "\nGK3TRIAL 1\nversion=0.4.0\nslot=b\ntries=3\nid=0123456789abcdef\n",
        "GK3TRIAL 1\nslot=b\ntries=3\nid=0123456789abcdef\n",               /* 缺 version */
        "GK3TRIAL 1\nversion=0.4.0\ntries=3\nid=0123456789abcdef\n",        /* 缺 slot */
        "GK3TRIAL 1\nversion=0.4.0\nslot=b\nid=0123456789abcdef\n",         /* 缺 tries */
        "GK3TRIAL 1\nversion=0.4.0\nslot=b\ntries=3\n",                     /* 缺 id */
        "GK3TRIAL 1\nversion=\nslot=b\ntries=3\nid=0123456789abcdef\n",
        "GK3TRIAL 1\nversion=current\nslot=b\ntries=3\nid=0123456789abcdef\n",
        "GK3TRIAL 1\nversion=0.4 .0\nslot=b\ntries=3\nid=0123456789abcdef\n",
        "GK3TRIAL 1\nversion=0.4.0\nslot=c\ntries=3\nid=0123456789abcdef\n",
        "GK3TRIAL 1\nversion=0.4.0\nslot=_b\ntries=3\nid=0123456789abcdef\n",
        "GK3TRIAL 1\nversion=0.4.0\nslot=b\ntries=0\nid=0123456789abcdef\n",
        "GK3TRIAL 1\nversion=0.4.0\nslot=b\ntries=8\nid=0123456789abcdef\n",
        "GK3TRIAL 1\nversion=0.4.0\nslot=b\ntries=03\nid=0123456789abcdef\n",
        "GK3TRIAL 1\nversion=0.4.0\nslot=b\ntries=3\nid=0123456789ABCDEF\n",   /* 大写 */
        "GK3TRIAL 1\nversion=0.4.0\nslot=b\ntries=3\nid=0123456789abcde\n",    /* 15 位 */
        "GK3TRIAL 1\nversion=0.4.0\nslot=b\ntries=3\nid=0123456789abcdef0\n",  /* 17 位 */
        "GK3TRIAL 1\nversion=0.4.0\nslot=b\ntries=3\nid=0000000000000000\n",   /* 全 0 */
        "GK3TRIAL 1\nversion=0.4.0\nslot=b\ntries=3\nid=0123456789abcdeg\n",
        "GK3TRIAL 1\nversion=0.4.0\nversion=0.5.0\nslot=b\ntries=3\nid=0123456789abcdef\n",   /* 重复的键 */
        "GK3TRIAL 1\nversion=0.4.0\nslot=b\nslot=b\ntries=3\nid=0123456789abcdef\n",
        "GK3TRIAL 1\nversion =0.4.0\nslot=b\ntries=3\nid=0123456789abcdef\n",                /* = 前多空格：不认识的键 */
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        memset(&r, 0x5a, sizeof(r));
        CHECK(parse_str(bad[i], &r) == GK3_EINVAL && !r.id && !r.ver[0], "反例 #%zu", i);
    }
    {   /* NUL、非 ASCII、超过 256 字节 */
        uint8_t b[400];
        size_t n = strlen(ok);
        memcpy(b, ok, n);
        b[20] = 0;
        CHECK_EQ(gk3_s2req_parse(b, n, &r), GK3_EINVAL);
        memcpy(b, ok, n);
        b[n - 3] = 0xc3;
        CHECK_EQ(gk3_s2req_parse(b, n, &r), GK3_EINVAL);
        memcpy(b, ok, n);
        memset(b + n, '#', sizeof(b) - n);
        b[n + 10] = '\n';
        CHECK_EQ(gk3_s2req_parse(b, 256, &r), GK3_OK);                 /* 正好 256 字节：认（结尾是不认识的行） */
        CHECK_EQ(gk3_s2req_parse(b, 257, &r), GK3_EINVAL);
        CHECK_EQ(gk3_s2req_parse(NULL, 0, &r), GK3_EINVAL);
    }
}

/* ------------------------------------------------------------------ 第一级的决定 */

static void t_decide(void)
{
    uint8_t rec[GK3_REC_SIZE], before[GK3_REC_SIZE];
    gk3_s1plan p;
    gk3_s2req q;
    gk3_s2rec s;
    gk3_event e;

#define CAND(i, v, k) (p.n > (i) && !strcmp(p.c[i].ver, v) && p.c[i].kind == (k))

    /* 无记录（misc 那 2 KiB 全零）、没有登记：不写，没有首选候选，why = no_cur */
    memset(rec, 0, sizeof(rec));
    dirs("V0", "V1", NULL);
    gk3_s1_decide(rec, false, true, NULL, dir_ok, NULL, &p);
    CHECK(!p.rec_write && p.n == 0 && p.why == GK3_S1W_NO_CUR && gk3_is_zero(rec, sizeof(rec)),
          "无记录：不写、无候选、no_cur");
    /* 无效记录（CRC 坏）、没有登记：同上，记录一个字节不改（第一级只在采纳登记时重建） */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_NONE, 0, 0xff, 0, "", "V0");
    rec[100] ^= 1;
    memcpy(before, rec, sizeof(rec));
    gk3_s1_decide(rec, false, true, NULL, dir_ok, NULL, &p);
    CHECK(!p.rec_write && p.n == 0 && p.why == GK3_S1W_NO_CUR && !memcmp(rec, before, sizeof(rec)),
          "无效记录：不读其中的版本块、不写");
    /* 无效记录 + 登记：重建后采纳、试启动 */
    req_set(&q, "V1", 1, 3, 0x11);
    gk3_s1_decide(rec, false, true, &q, dir_ok, NULL, &p);
    gk3_rec_seal(rec);
    gk3_rec_s2_get(rec, &s);
    CHECK(p.rec_write && gk3_rec_validate(rec) == GK3_OK && s.trial_state == GK3_S2T_PENDING && s.trial_left == 2 &&
          s.trial_slot == 1 && s.req_id == 0x11 && !strcmp(s.trial_ver, "V1") && !s.cur_ver[0] && p.n == 1 &&
          CAND(0, "V1", GK3_S1C_TRIAL) && p.why == GK3_S1W_NO_CUR && !gk3_rec_migrated(rec),
          "无效记录 + 登记：gk3_rec_init 重建、采纳、left 3→2、试启动版本作首选；no_cur");
    /* 版本号不同的记录（以后的格式）+ 登记：不重建、不写、不读版本块 */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_NONE, 0, 0xff, 0, "", "V0");
    rec[4] = 2;
    gk3_rec_seal(rec);
    CHECK_EQ(gk3_rec_validate(rec), GK3_EVERSION);
    memcpy(before, rec, sizeof(rec));
    gk3_s1_decide(rec, false, false, &q, dir_ok, NULL, &p);
    CHECK(!p.rec_write && p.n == 0 && p.why == GK3_S1W_NO_CUR && !memcmp(rec, before, sizeof(rec)),
          "版本号不同：rec_write 为假、记录逐字节不变、版本块不读（连 cur_ver 也不用）");
    /* 记录不可写时即使说它有效也按读不到处理（rec_ok 只在 rec_wr 也为真时成立） */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_PENDING, 2, 0, 0x10, "V1", "V0");
    memcpy(before, rec, sizeof(rec));
    gk3_s1_decide(rec, true, false, &q, dir_ok, NULL, &p);
    CHECK(!p.rec_write && p.n == 0 && p.why == GK3_S1W_NO_CUR && !memcmp(rec, before, sizeof(rec)),
          "rec_wr 为假：不采纳、不扣次数、不写");

    /* 登记采纳：当前 V0，登记 V1（槽 b、3 次），V1 目录在 */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_NONE, 0, 0xff, 0, "", "V0");
    g_dir_calls = 0;
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    gk3_rec_s2_get(rec, &s);
    CHECK(p.rec_write && s.req_id == 0x11 && s.trial_state == GK3_S2T_PENDING && s.trial_left == 2 &&
          s.trial_slot == 1 && !strcmp(s.trial_ver, "V1") && !strcmp(s.cur_ver, "V0") && p.n == 2 &&
          CAND(0, "V1", GK3_S1C_TRIAL) && CAND(1, "V0", GK3_S1C_CUR) && p.why == 0 && g_dir_calls == 1 &&
          nev(rec, NULL) == 0, "采纳：left 3→2，候选 V1（试启动）、V0（当前），只查了一次目录、没有事件");
    /* 同一 id 不重复采纳：之后每次只扣次数 */
    gk3_rec_seal(rec);
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    gk3_rec_s2_get(rec, &s);
    CHECK(p.rec_write && s.trial_left == 1 && CAND(0, "V1", GK3_S1C_TRIAL) && CAND(1, "V0", GK3_S1C_CUR),
          "同 id 第二次：不重新采纳，left 2→1");
    gk3_rec_seal(rec);
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    gk3_rec_s2_get(rec, &s);
    CHECK(s.trial_left == 0 && s.trial_state == GK3_S2T_PENDING && CAND(0, "V1", GK3_S1C_TRIAL), "left 1→0，仍试这一次");
    /* 次数用完 */
    gk3_rec_seal(rec);
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    gk3_rec_s2_get(rec, &s);
    CHECK(p.rec_write && s.trial_state == GK3_S2T_FAILED && s.trial_left == 0 && !strcmp(s.trial_ver, "V1") &&
          p.n == 1 && CAND(0, "V0", GK3_S1C_CUR) && p.why == GK3_S1W_TRIAL_EXHAUSTED && nev(rec, &e) == 1 &&
          e.code == GK3_EV_S2_TRIAL_FAILED && e.slot == 1 && e.aux == GK3_S2F_EXHAUSTED,
          "次数用完：FAILED（trial_ver 保留）、事件 s2_trial_failed(slot b, aux 1)、只剩当前版本");
    /* FAILED 之后：同一份登记不再采纳，什么都不写 */
    gk3_rec_seal(rec);
    memcpy(before, rec, sizeof(rec));
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    CHECK(!p.rec_write && p.n == 1 && CAND(0, "V0", GK3_S1C_CUR) && p.why == 0 && !memcmp(rec, before, sizeof(rec)),
          "FAILED 留在记录里：不写、只加载当前版本");
    /* 已失败的试启动被下一份登记覆盖 */
    req_set(&q, "V2", 0, 3, 0x22);
    dirs("V0", "V1", "V2");
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    gk3_rec_s2_get(rec, &s);
    CHECK(p.rec_write && s.req_id == 0x22 && s.trial_state == GK3_S2T_PENDING && s.trial_left == 2 &&
          s.trial_slot == 0 && !strcmp(s.trial_ver, "V2") && CAND(0, "V2", GK3_S1C_TRIAL) && CAND(1, "V0", GK3_S1C_CUR),
          "下一份登记覆盖失败的 V1");
    /* 登记版本等于当前版本：只记 id，清空试启动字段（进行中的 V2 一并清掉） */
    gk3_rec_seal(rec);
    req_set(&q, "v0", 1, 3, 0x33);                      /* 只差大小写：同一个目录 */
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    gk3_rec_s2_get(rec, &s);
    CHECK(p.rec_write && s.req_id == 0x33 && s.trial_state == GK3_S2T_NONE && s.trial_left == 0 &&
          s.trial_slot == 0xff && !s.trial_ver[0] && !strcmp(s.cur_ver, "V0") && p.n == 1 &&
          CAND(0, "V0", GK3_S1C_CUR) && p.why == 0, "登记版本 = 当前版本：不试启动、清空试启动字段、只记 id");
    /* 同样清掉一个失败的试启动 */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_FAILED, 0, 1, 0x44, "V1", "V0");
    req_set(&q, "V0", 0, 3, 0x55);
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    gk3_rec_s2_get(rec, &s);
    CHECK(s.trial_state == GK3_S2T_NONE && !s.trial_ver[0] && s.req_id == 0x55, "登记 = 当前版本时失败记录也清掉");
    /* 目录缺失：采纳后立即标失败（aux 5） */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_NONE, 0, 0xff, 0, "", "V0");
    req_set(&q, "V9", 1, 3, 0x66);
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    gk3_rec_s2_get(rec, &s);
    CHECK(p.rec_write && s.trial_state == GK3_S2T_FAILED && s.trial_left == 0 && !strcmp(s.trial_ver, "V9") &&
          s.req_id == 0x66 && p.n == 1 && CAND(0, "V0", GK3_S1C_CUR) && p.why == GK3_S1W_TRIAL_MISSING &&
          nev(rec, &e) == 1 && e.code == GK3_EV_S2_TRIAL_FAILED && e.slot == 1 && e.aux == GK3_S2F_MISSING,
          "目录缺失：FAILED、事件(aux 5)、why trial_missing");
    /* 写回失败：这次不试启动 */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_NONE, 0, 0xff, 0, "", "V0");
    req_set(&q, "V1", 0, 3, 0x77);
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    CHECK(gk3_s1_plan_nowrite(&p) && p.n == 1 && CAND(0, "V0", GK3_S1C_CUR) && p.why == GK3_S1W_TRIAL_NOWRITE &&
          !p.c[1].ver[0], "写回失败：去掉试启动候选、why trial_nowrite");
    CHECK(!gk3_s1_plan_nowrite(&p) && p.n == 1 && p.why == GK3_S1W_TRIAL_NOWRITE, "没有试启动候选时什么都不改");
    /* 没有当前版本时写回失败：一个候选都不剩（调用方接着用指针文件、目录扫描） */
    gk3_rec_init(rec);
    req_set(&q, "V1", 0, 3, 0x78);
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    CHECK(p.n == 1 && CAND(0, "V1", GK3_S1C_TRIAL) && p.why == GK3_S1W_NO_CUR, "没有当前版本：只有试启动候选");
    CHECK(gk3_s1_plan_nowrite(&p) && p.n == 0 && p.why == (GK3_S1W_NO_CUR | GK3_S1W_TRIAL_NOWRITE),
          "写回失败：无候选，why no_cur + trial_nowrite");
    /* 有效记录、版本块不在、没有登记：只是 no_cur */
    gk3_rec_init(rec);
    memcpy(before, rec, sizeof(rec));
    gk3_s1_decide(rec, true, true, NULL, dir_ok, NULL, &p);
    CHECK(!p.rec_write && p.n == 0 && p.why == GK3_S1W_NO_CUR && !memcmp(rec, before, sizeof(rec)),
          "有效记录、没有版本块：不写");
    /* 正常开机：有当前版本、没有试启动 —— 记录逐字节不变（第一级正常路径对 misc 零写入） */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_NONE, 0, 0xff, 0x11, "", "V0");
    memcpy(before, rec, sizeof(rec));
    g_dir_calls = 0;
    gk3_s1_decide(rec, true, true, NULL, dir_ok, NULL, &p);
    CHECK(!p.rec_write && p.n == 1 && CAND(0, "V0", GK3_S1C_CUR) && p.why == 0 && g_dir_calls == 0 &&
          !memcmp(rec, before, sizeof(rec)), "正常开机：只有当前版本、不查目录、不写");
    /* 已采纳的登记文件还在（HAL 还没删）：不重复采纳、不写 */
    req_set(&q, "V0", 1, 3, 0x11);
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    CHECK(!p.rec_write && p.n == 1 && !memcmp(rec, before, sizeof(rec)), "登记 id = req_id：不写");
    /* 进行中、但 trial_ver 是空串（不合规的串读成空）：按目录缺失 */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_PENDING, 2, 0, 0x88, "", "V0");
    gk3_s1_decide(rec, true, true, NULL, dir_ok, NULL, &p);
    CHECK(p.why == GK3_S1W_TRIAL_MISSING && p.n == 1 && CAND(0, "V0", GK3_S1C_CUR), "空的 trial_ver：按目录缺失");
    /* 试启动版本 = 当前版本（只有手工改出来的记录会这样）：同名只放一次 */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_PENDING, 2, 0, 0x88, "V0", "V0");
    gk3_s1_decide(rec, true, true, NULL, dir_ok, NULL, &p);
    CHECK(p.n == 1 && CAND(0, "V0", GK3_S1C_TRIAL), "试启动版本 = 当前版本：只有一个候选");
    /* dir_ok 为 NULL：当作目录缺失 */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_PENDING, 2, 0, 0x88, "V1", "V0");
    gk3_s1_decide(rec, true, true, NULL, NULL, NULL, &p);
    CHECK(p.why == GK3_S1W_TRIAL_MISSING, "没有 dir_ok 回调：按目录缺失");
#undef CAND
}

static void t_failed_skip(void)
{
    uint8_t rec[GK3_REC_SIZE], before[GK3_REC_SIZE];
    gk3_s2rec s;
    gk3_s2req q;
    gk3_event e;

    /* gk3_s1_trial_failed */
    gk3_rec_init(rec);
    memcpy(before, rec, sizeof(rec));
    CHECK(!gk3_s1_trial_failed(rec, GK3_S2F_RETURNED) && !memcmp(rec, before, sizeof(rec)), "版本块不在：不改");
    s2_set(rec, GK3_S2T_NONE, 0, 0xff, 1, "", "V0");
    memcpy(before, rec, sizeof(rec));
    CHECK(!gk3_s1_trial_failed(rec, GK3_S2F_RETURNED) && !memcmp(rec, before, sizeof(rec)), "没有试启动：不改");
    s2_set(rec, GK3_S2T_FAILED, 0, 1, 1, "V1", "V0");
    memcpy(before, rec, sizeof(rec));
    CHECK(!gk3_s1_trial_failed(rec, GK3_S2F_FAILOPEN) && !memcmp(rec, before, sizeof(rec)), "已失败：不改、不重复记事件");
    s2_set(rec, GK3_S2T_PENDING, 2, 0, 1, "V1", "V0");
    CHECK(gk3_s1_trial_failed(rec, GK3_S2F_BOOT_CORRUPT), "进行中：标失败");
    gk3_rec_s2_get(rec, &s);
    CHECK(s.trial_state == GK3_S2T_FAILED && s.trial_left == 0 && !strcmp(s.trial_ver, "V1") && s.trial_slot == 0 &&
          !strcmp(s.cur_ver, "V0") && nev(rec, &e) == 1 && e.code == GK3_EV_S2_TRIAL_FAILED && e.slot == 0 &&
          e.aux == GK3_S2F_BOOT_CORRUPT, "FAILED、left 0、trial_ver 保留、事件(slot a, aux 7)");

    /* gk3_s1_scan_skip */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_PENDING, 2, 0, 0x10, "V1", "V0");
    CHECK(gk3_s1_scan_skip(rec, true, NULL, "V1") && gk3_s1_scan_skip(rec, true, NULL, "v1") &&
          !gk3_s1_scan_skip(rec, true, NULL, "V0") && !gk3_s1_scan_skip(rec, true, NULL, "V2"),
          "进行中的 trial_ver 跳过（不分大小写），别的不跳");
    s2_set(rec, GK3_S2T_FAILED, 0, 0, 0x10, "V1", "V0");
    CHECK(gk3_s1_scan_skip(rec, true, NULL, "V1") && !gk3_s1_scan_skip(rec, true, NULL, "V0"), "失败的 trial_ver 跳过");
    s2_set(rec, GK3_S2T_NONE, 0, 0xff, 0x10, "V1", "V0");
    CHECK(!gk3_s1_scan_skip(rec, true, NULL, "V1"), "没有试启动时 trial_ver 字段不算");
    /* 未采纳的登记里的版本 */
    req_set(&q, "V2", 0, 3, 0x20);
    CHECK(gk3_s1_scan_skip(rec, true, &q, "V2") && !gk3_s1_scan_skip(rec, true, &q, "V0"),
          "登记的 id 不等于 req_id（没被采纳）：跳过登记里的版本");
    /* 已采纳的登记不另外跳过（登记版本 = 当前版本时清掉了试启动，这个版本照常可以扫描） */
    s2_set(rec, GK3_S2T_NONE, 0, 0xff, 0x20, "", "V0");
    req_set(&q, "V0", 0, 3, 0x20);
    CHECK(!gk3_s1_scan_skip(rec, true, &q, "V0"), "已采纳：不另外跳过");
    /* 记录无效：只看登记 */
    req_set(&q, "V3", 0, 3, 0x30);
    s2_set(rec, GK3_S2T_FAILED, 0, 0, 0x30, "V1", "V0");
    CHECK(gk3_s1_scan_skip(rec, false, &q, "V3") && !gk3_s1_scan_skip(rec, false, &q, "V1") &&
          !gk3_s1_scan_skip(rec, false, NULL, "V1"), "记录无效：不读版本块，登记里的版本跳过");
}

/* 写回失败之后的目录扫描（评审 A2）：第一级把记录换回读到的那份再排除。采纳登记时内存里的 trial_ver 被登记的版本
 * 覆盖，那份记录没写进 misc；拿它排除，盘上失败的版本就会经扫描加载（它若开机即卡死，每次开机都重复）。 */
static void t_nowrite_scan(void)
{
    uint8_t rec[GK3_REC_SIZE], read[GK3_REC_SIZE];
    gk3_s1plan p;
    gk3_s2req q;

    /* 盘上：V1 试启动失败、没有当前版本；ESP 上 V0、V1、V2，新登记 V2 */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_FAILED, 0, 0, 0x77, "V1", "");
    memcpy(read, rec, sizeof(rec));
    req_set(&q, "V2", 0, 3, 0x88);
    dirs("V0", "V1", "V2");
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    CHECK(p.rec_write && p.n == 1 && p.c[0].kind == GK3_S1C_TRIAL && !strcmp(p.c[0].ver, "V2") &&
          !gk3_s1_scan_skip(rec, true, &q, "V1"),
          "采纳 V2 覆盖了内存里的失败记录：按这份没写进去的记录，盘上失败的 V1 不再被跳过");
    CHECK(gk3_s1_plan_nowrite(&p) && p.n == 0 && p.why == (GK3_S1W_NO_CUR | GK3_S1W_TRIAL_NOWRITE),
          "写回失败：不试 V2，没有首选候选");
    CHECK(gk3_s1_scan_skip(read, true, &q, "V1") && gk3_s1_scan_skip(read, true, &q, "v2") &&
          !gk3_s1_scan_skip(read, true, &q, "V0"),
          "按读到的记录：失败的 V1 按记录跳过，V2 按未采纳的登记跳过，V0 照常扫描");
    /* 盘上：V1 试启动进行中（left 2），同一份登记已采纳；扣次数写不回去 */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_PENDING, 2, 0, 0x88, "V1", "");
    memcpy(read, rec, sizeof(rec));
    req_set(&q, "V1", 0, 3, 0x88);
    gk3_s1_decide(rec, true, true, &q, dir_ok, NULL, &p);
    CHECK(p.rec_write && gk3_s1_plan_nowrite(&p) && p.n == 0 && gk3_s1_scan_skip(read, true, &q, "V1") &&
          !gk3_s1_scan_skip(read, true, &q, "V0"), "扣次数写不回去：进行中的 V1 照样按读到的记录跳过");
    /* 盘上记录无效（CRC 坏）、有登记：重建、采纳后写不回去 —— 换回无效的那份，登记里的版本按未采纳跳过 */
    gk3_rec_init(rec);
    s2_set(rec, GK3_S2T_FAILED, 0, 0, 0x77, "V1", "V0");
    rec[100] ^= 1;
    memcpy(read, rec, sizeof(rec));
    req_set(&q, "V2", 0, 3, 0x99);
    gk3_s1_decide(rec, false, true, &q, dir_ok, NULL, &p);
    CHECK(p.rec_write && gk3_s1_plan_nowrite(&p) && p.n == 0 && gk3_s1_scan_skip(read, false, &q, "V2") &&
          !gk3_s1_scan_skip(read, false, &q, "V0"),
          "记录无效、重建后写不回去：读到的记录不可信，只按未采纳的登记跳过 V2");
}

/* ------------------------------------------------------------------ gk3.s1why 与 LoadOptions */

static void t_opts(void)
{
    char b[200];
    uint16_t w, in[200], out[300];
    long n;

    CHECK_EQ(gk3_s1why_format(0, b, sizeof(b)), 0);
    CHECK_STR(b, "");
    CHECK(gk3_s1why_format(GK3_S1W_POINTER | GK3_S1W_TRIAL_RETURNED | GK3_S1W_NO_CUR, b, sizeof(b)) > 0, "格式化");
    CHECK_STR(b, "trial_returned,no_cur,pointer");
    CHECK(gk3_s1why_format(0x3ff, b, sizeof(b)) == 111, "十项全有：111 字节（第二级的读取缓冲要 ≥128）");
    CHECK_STR(b, "trial_missing,trial_exhausted,trial_nowrite,trial_load,trial_returned,no_cur,cur_load,"
                 "cur_returned,pointer,scan");
    CHECK(gk3_s1why_parse(b, &w) == GK3_OK && w == 0x3ff, "往返");
    CHECK_EQ(gk3_s1why_format(0x3ff, b, 111), -1);
    CHECK(gk3_s1why_parse("scan", &w) == GK3_OK && w == GK3_S1W_SCAN, "一项");
    CHECK(gk3_s1why_parse("pointer,no_cur", &w) == GK3_OK && w == (GK3_S1W_POINTER | GK3_S1W_NO_CUR), "顺序不限");
    /* 以后的第一级新增的原因：跳过，其余照用 */
    CHECK(gk3_s1why_parse("no_cur,foo", &w) == GK3_OK && w == GK3_S1W_NO_CUR, "不认识的项跳过");
    CHECK(gk3_s1why_parse("future_a,scan,future_b", &w) == GK3_OK && w == GK3_S1W_SCAN, "不认识的项在两头");
    w = 0x5a5a;
    CHECK(gk3_s1why_parse("foo", &w) == GK3_OK && w == 0, "只有不认识的项：0");
    CHECK(gk3_s1why_parse("new_reason2", &w) == GK3_OK && w == 0, "不认识的项可以有数字");
    {
        /* 后五项：不认识的项也只许 [a-z0-9_]，原文要原样进 Android 的 cmdline */
        static const char *const bad[] = {"", ",", "scan,", ",scan", "scan,,pointer", "foo,", ",foo", "foo,,scan",
                                          "scan,a!b", "scan,a\"b", "pointer,future?", "Scan", "scan,x y"};
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            w = 0x5a5a;
            CHECK(gk3_s1why_parse(bad[i], &w) == GK3_EINVAL && w == 0, "反例 \"%s\"", bad[i]);
        }
    }
    CHECK(gk3_s1why_name(0) && !strcmp(gk3_s1why_name(0), "trial_missing") && !strcmp(gk3_s1why_name(9), "scan") &&
          !gk3_s1why_name(10), "名字");
    CHECK_EQ(GK3_S1W_EV_AUX(GK3_S1W_NO_CUR | GK3_S1W_TRIAL_RETURNED), 1);
    CHECK_EQ(GK3_S1W_EV_AUX(GK3_S1W_CUR_LOAD | GK3_S1W_SCAN), 0x12);
    CHECK_EQ(GK3_S1W_EV_AUX(GK3_S1W_TRIAL_MISSING | GK3_S1W_TRIAL_NOWRITE), 0);
    CHECK_EQ(GK3_S1W_EV_AUX(0x3ff), 0x1f);

    /* LoadOptions：外层的选项原样转交，只去掉我们的五个键（伪造的 gk3.trial=1 等） */
    u16("gk3.slot=b gk3.trial=1  gk3.s1=evil\tgk3.ver=x gk3.s1abi=9 gk3.s1why=scan gk3.observe=0", in);
    n = gk3_s1_loadopts(in, 200, "0.4.0", "0.4.0-1-gabc", false, 0, out, 300);
    CHECK(n > 0 && u16_eq(out, "gk3.slot=b gk3.observe=0 gk3.s1=0.4.0 gk3.s1abi=1 gk3.ver=0.4.0-1-gabc gk3.trial=0"),
          "去掉 gk3.s1= gk3.s1abi= gk3.ver= gk3.trial= gk3.s1why=，其余照转");
    if (n <= 0 || !u16_eq(out, "gk3.slot=b gk3.observe=0 gk3.s1=0.4.0 gk3.s1abi=1 gk3.ver=0.4.0-1-gabc gk3.trial=0"))
        u16_print("    得到 ", out);
    CHECK_EQ(n, (long)strlen("gk3.slot=b gk3.observe=0 gk3.s1=0.4.0 gk3.s1abi=1 gk3.ver=0.4.0-1-gabc gk3.trial=0"));
    n = gk3_s1_loadopts(NULL, 0, "0.4.0", "V1", true, GK3_S1W_TRIAL_RETURNED | GK3_S1W_NO_CUR | GK3_S1W_POINTER, out,
                        300);
    CHECK(n > 0 && u16_eq(out, "gk3.s1=0.4.0 gk3.s1abi=1 gk3.ver=V1 gk3.trial=1 gk3.s1why=trial_returned,no_cur,pointer"),
          "外层没有选项：只有我们的键；why 不为 0 时带 gk3.s1why");
    u16("  ", in);
    n = gk3_s1_loadopts(in, 3, "dev", "V1", false, 0, out, 300);
    CHECK(n > 0 && u16_eq(out, "gk3.s1=dev gk3.s1abi=1 gk3.ver=V1 gk3.trial=0"), "只有空白：同上");
    /* 不是我们的键：前缀不全的照转（gk3.s1abix=、gk3.trial 没有等号、gk3.version=） */
    u16("gk3.s1abix=1 gk3.trial gk3.version=2 xgk3.s1=3", in);
    n = gk3_s1_loadopts(in, 200, "a", "b", false, 0, out, 300);
    CHECK(n > 0 && u16_eq(out, "gk3.s1abix=1 gk3.trial gk3.version=2 xgk3.s1=3 gk3.s1=a gk3.s1abi=1 gk3.ver=b gk3.trial=0"),
          "只去掉恰好以这五个前缀开头的词");
    /* 非 ASCII 字符原样转交；in_chars 截断、遇 NUL 停 */
    u16("x=1 y=2", in);
    in[2] = 0x4e2d;
    n = gk3_s1_loadopts(in, 3, "a", "b", false, 0, out, 300);
    CHECK(n == 3 + 1 + 42 && out[0] == 'x' && out[2] == 0x4e2d && out[3] == ' ' && out[4] == 'g', "UCS-2 原样、in_chars 截断");
    in[1] = 0;
    n = gk3_s1_loadopts(in, 200, "a", "b", false, 0, out, 300);
    CHECK(n > 0 && out[0] == 'x' && out[1] == ' ' && out[2] == 'g', "遇 NUL 停");
    /* 放不下、参数不合规 */
    u16("gk3.slot=b", in);
    n = gk3_s1_loadopts(in, 200, "0.4.0", "V1", false, 0, out, 300);
    CHECK(gk3_s1_loadopts(in, 200, "0.4.0", "V1", false, 0, out, (size_t)n) == -1 && out[n - 1] == 0, "差一个 NUL：-1");
    CHECK(gk3_s1_loadopts(in, 200, "0.4.0", "V1", false, 0, out, (size_t)n + 1) == n, "正好放下");
    CHECK(gk3_s1_loadopts(in, 200, "0.4 0", "V1", false, 0, out, 300) == -1 &&
          gk3_s1_loadopts(in, 200, "0.4.0", "trial", false, 0, out, 300) == -1 &&
          gk3_s1_loadopts(in, 200, "0.4.0", NULL, false, 0, out, 300) == -1, "版本串不合规：-1");
}

void test_s2(void)
{
    t_block();
    t_ver();
    t_req();
    t_decide();
    t_failed_skip();
    t_nowrite_scan();
    t_opts();
}
