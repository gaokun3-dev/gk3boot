/* EC 的开机看门狗（core/src/ecwdt.c）：帧、回包校验与重试。PEC 的期望值由 experiments/ec-boot-watchdog-20261213 的
 * ec_frame.py 按固件 HwEcLib 的算法算出（初值 CRC8(0x70) = 0x57 与固件里的常数一致）。 */
#include "t.h"

/* 假传输：第 n 次尝试按 script[n] 行事（越界按最后一项）；记下调用次数、等待、最后一次收到的帧 */
enum { X_OK, X_FAIL, X_SHORT, X_BADPEC, X_FAIL_FILL, X_OK_NOWRITE };
typedef struct {
    const int *script;
    unsigned n_script, calls, sleeps, slept_ms;
    uint8_t req[GK3_EC_WDT_FRAME];
    size_t req_len, rsp_len;
} fake_ec;

static int fake_xfer(void *c, uint8_t *req, size_t req_len, uint8_t *rsp, size_t rsp_len, size_t *done)
{
    fake_ec *f = c;
    int act = f->script[f->calls < f->n_script ? f->calls : f->n_script - 1];
    f->calls++;
    f->req_len = req_len;
    f->rsp_len = rsp_len;
    memcpy(f->req, req, req_len < sizeof(f->req) ? req_len : sizeof(f->req));
    /* 对停止帧（op 3）合格的回包 00 00 a0；op 1 用 00 00 b3 */
    uint8_t pec = req[3] == GK3_EC_WDT_ARM ? 0xb3 : 0xa0;
    *done = req_len + rsp_len;
    switch (act) {
    case X_OK:
        rsp[0] = 0, rsp[1] = 0, rsp[2] = pec;
        return 0;
    case X_FAIL:
        *done = 0;
        return -1;
    case X_FAIL_FILL:          /* 传输报失败，但缓冲里留下了像样的回包：下一次尝试前必须清零 */
        rsp[0] = 0, rsp[1] = 0, rsp[2] = pec;
        return -1;
    case X_SHORT:
        rsp[0] = 0, rsp[1] = 0, rsp[2] = pec;
        *done = req_len + rsp_len - 1;
        return 0;
    case X_BADPEC:
        rsp[0] = 0, rsp[1] = 0, rsp[2] = pec ^ 1;
        return 0;
    default:                   /* X_OK_NOWRITE：报成功，却什么也没读进来 */
        return 0;
    }
}

static void fake_sleep(void *c, unsigned ms)
{
    fake_ec *f = c;
    f->sleeps++;
    f->slept_ms += ms;
}

static gk3_err run_send(const int *script, unsigned n, uint8_t op, uint16_t sec, fake_ec *f, unsigned *tries)
{
    memset(f, 0, sizeof(*f));
    f->script = script;
    f->n_script = n;
    gk3_ec_io io = {fake_xfer, fake_sleep, f};
    uint8_t rsp[GK3_EC_WDT_RSP];
    return gk3_ec_wdt_send(&io, op, sec, rsp, tries);
}

static void test_ecwdt_send(void)
{
    fake_ec f;
    unsigned tries = 99;
    static const uint8_t stop[] = {0x02, 0x55, 0x03, 0x03, 0x00, 0x00};

    static const int ok[] = {X_OK};
    CHECK(run_send(ok, 1, GK3_EC_WDT_STOP, 0, &f, &tries) == GK3_OK && tries == 1 && f.calls == 1 && f.sleeps == 0,
          "第一次就成功：试 1 次、不等待");
    CHECK(f.req_len == GK3_EC_WDT_FRAME && f.rsp_len == GK3_EC_WDT_RSP && memcmp(f.req, stop, sizeof(stop)) == 0,
          "交给传输的是停止帧 02 55 03 03 00 00，写 6 读 4");

    static const int ff_ok[] = {X_FAIL, X_FAIL, X_OK};
    CHECK(run_send(ff_ok, 3, GK3_EC_WDT_STOP, 0, &f, &tries) == GK3_OK && tries == 3 && f.sleeps == 2 &&
              f.slept_ms == 2 * GK3_EC_RETRY_MS,
          "两次传输失败、第三次成功：试 3 次，中间等两次 20 ms");

    static const int fail[] = {X_FAIL};
    CHECK(run_send(fail, 1, GK3_EC_WDT_STOP, 0, &f, &tries) == GK3_EIO && tries == GK3_EC_TRIES &&
              f.calls == GK3_EC_TRIES && f.sleeps == GK3_EC_TRIES - 1,
          "一直失败：试满 3 次后 GK3_EIO，不多试");

    static const int short_ok[] = {X_SHORT, X_OK};
    CHECK(run_send(short_ok, 2, GK3_EC_WDT_STOP, 0, &f, &tries) == GK3_OK && tries == 2,
          "传输字节数少一个算失败，重试");
    static const int short_all[] = {X_SHORT};
    CHECK(run_send(short_all, 1, GK3_EC_WDT_STOP, 0, &f, &tries) == GK3_EIO, "字节数一直不对 ⇒ GK3_EIO");

    static const int badpec[] = {X_BADPEC};
    CHECK(run_send(badpec, 1, GK3_EC_WDT_STOP, 0, &f, &tries) == GK3_ECRC && tries == GK3_EC_TRIES,
          "PEC 一直不对：试满 3 次后 GK3_ECRC");

    static const int stale[] = {X_FAIL_FILL, X_OK_NOWRITE};
    CHECK(run_send(stale, 2, GK3_EC_WDT_STOP, 0, &f, &tries) == GK3_ECRC,
          "上一次失败留在缓冲里的回包不算数（每次尝试前清零）");

    static const int ok_arm[] = {X_OK};
    static const uint8_t arm[] = {0x02, 0x55, 0x03, 0x01, 0x00, 0x3c};
    CHECK(run_send(ok_arm, 1, GK3_EC_WDT_ARM, 60, &f, &tries) == GK3_OK && memcmp(f.req, arm, sizeof(arm)) == 0,
          "武装 60 秒：帧 02 55 03 01 00 3c，回包按武装的 PEC 校验");

    uint8_t rsp[GK3_EC_WDT_RSP];
    gk3_ec_io none = {NULL, NULL, NULL};
    tries = 99;
    CHECK(gk3_ec_wdt_send(NULL, GK3_EC_WDT_STOP, 0, rsp, &tries) == GK3_EINVAL && tries == 0, "没有 io ⇒ GK3_EINVAL");
    CHECK(gk3_ec_wdt_send(&none, GK3_EC_WDT_STOP, 0, rsp, NULL) == GK3_EINVAL, "没有传输函数 ⇒ GK3_EINVAL");
    gk3_ec_io nosleep = {fake_xfer, NULL, &f};
    memset(&f, 0, sizeof(f));
    f.script = ff_ok;
    f.n_script = 3;
    CHECK(gk3_ec_wdt_send(&nosleep, GK3_EC_WDT_STOP, 0, rsp, &tries) == GK3_OK && tries == 3,
          "没有等待函数时照样重试");
}

void test_ecwdt(void)
{
    uint8_t f[GK3_EC_WDT_FRAME];
    gk3_ec_wdt_frame(GK3_EC_WDT_STOP, 0, f);
    static const uint8_t stop[] = {0x02, 0x55, 0x03, 0x03, 0x00, 0x00};
    CHECK(memcmp(f, stop, sizeof(stop)) == 0, "停止帧 02 55 03 03 00 00");
    uint8_t a[GK3_EC_WDT_FRAME];
    gk3_ec_wdt_frame(GK3_EC_WDT_ARM, 60, a);
    static const uint8_t arm[] = {0x02, 0x55, 0x03, 0x01, 0x00, 0x3c};
    CHECK(memcmp(a, arm, sizeof(arm)) == 0, "以 60 武装 02 55 03 01 00 3c");

    uint8_t w = 0x70;
    CHECK(gk3_ec_crc8(0, &w, 1) == 0x57, "CRC8(0x70) = 0x57（固件里的初值常数）");

    uint8_t r1[] = {0x00, 0x00, 0xa0, 0xff};
    CHECK(gk3_ec_check(f, sizeof(f), r1, sizeof(r1), 1) == GK3_OK, "停止：回包 00 00 + PEC a0");
    uint8_t r2[] = {0x00, 0x01, 0x00, 0x7c};
    CHECK(gk3_ec_check(f, sizeof(f), r2, sizeof(r2), 1) == GK3_OK, "停止：回包 00 01 00 + PEC 7c");
    uint8_t r3[] = {0x00, 0x01, 0x00, 0x05};
    CHECK(gk3_ec_check(a, sizeof(a), r3, sizeof(r3), 1) == GK3_OK, "武装：回包 00 01 00 + PEC 05");
    uint8_t r4[] = {0x00, 0x00, 0xb3, 0x00};
    CHECK(gk3_ec_check(a, sizeof(a), r4, sizeof(r4), 1) == GK3_OK, "武装：回包 00 00 + PEC b3");

    uint8_t bad_pec[] = {0x00, 0x01, 0x00, 0x7d};
    CHECK(gk3_ec_check(f, sizeof(f), bad_pec, sizeof(bad_pec), 1) == GK3_ECRC, "PEC 不对 ⇒ GK3_ECRC");
    uint8_t err[] = {0x01, 0x00, 0x00, 0x00};
    CHECK(gk3_ec_check(f, sizeof(f), err, sizeof(err), 1) == GK3_EIO, "err 非 0 ⇒ GK3_EIO");
    uint8_t too_long[] = {0x00, 0x02, 0x00, 0x00};
    CHECK(gk3_ec_check(f, sizeof(f), too_long, sizeof(too_long), 1) == GK3_ERANGE, "数据长度超过命令的回包长度 ⇒ GK3_ERANGE");
    uint8_t past_end[] = {0x00, 0x01, 0x00};
    CHECK(gk3_ec_check(f, sizeof(f), past_end, sizeof(past_end), 1) == GK3_ERANGE, "PEC 落在回包之外 ⇒ GK3_ERANGE");
    CHECK(gk3_ec_check(f, sizeof(f), r1, 2, 1) == GK3_EINVAL, "回包不足 3 字节 ⇒ GK3_EINVAL");
    CHECK(gk3_ec_check(NULL, 0, r1, sizeof(r1), 1) == GK3_EINVAL, "没有请求帧 ⇒ GK3_EINVAL");
    uint8_t zero[] = {0x00, 0x00, 0xa0, 0x00};
    CHECK(gk3_ec_check(f, sizeof(f), zero, sizeof(zero), 0) == GK3_EINVAL,
          "max_data 为 0（回包没有长度字节的命令）不归本函数管 ⇒ GK3_EINVAL");

    test_ecwdt_send();
}
