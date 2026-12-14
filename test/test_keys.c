/* 开机菜单的触发（README §5.5，core/src/keys.c）：假的时间线 —— 每个键按下、松开的时刻，sleep 推进假时钟。 */
#include "t.h"

typedef struct {
    uint64_t now;
    /* 电源键按着的区间 [p0, p1)，音量上 [u0, u1)，音量下 [d0, d1)（毫秒；p1 = 0 表示没按） */
    uint64_t p0, p1, u0, u1, d0, d1;
    bool fail;                 /* 读键出错（调用方按"没按"报） */
    bool frozen;               /* 时钟不走 */
    unsigned reads, sleeps, first_which;
} fake;

static bool in(uint64_t t, uint64_t a, uint64_t b) { return b && t >= a && t < b; }

static unsigned fk_read(void *ctx, unsigned which)
{
    fake *f = ctx;
    unsigned got = 0;
    if (!f->reads++)
        f->first_which = which;
    if (f->fail)
        return 0;
    if ((which & GK3_KEY_POWER) && in(f->now, f->p0, f->p1))
        got |= GK3_KEY_POWER;
    if ((which & GK3_KEY_UP) && in(f->now, f->u0, f->u1))
        got |= GK3_KEY_UP;
    if ((which & GK3_KEY_DOWN) && in(f->now, f->d0, f->d1))
        got |= GK3_KEY_DOWN;
    return got;
}

static uint64_t fk_now(void *ctx) { return ((fake *)ctx)->now; }

static void fk_sleep(void *ctx, unsigned ms)
{
    fake *f = ctx;
    f->sleeps++;
    if (!f->frozen)
        f->now += ms;
}

static bool run(fake *f, gk3_keys_out *o)
{
    gk3_keys_io io = {fk_read, fk_now, fk_sleep, f};
    return gk3_keys_menu(&io, o);
}

void test_keys(void)
{
    gk3_keys_out o;
    fake f;

    /* 电源键没按着：不显示，只读一次（只读电源键），不等待 —— 正常开机零等待 */
    memset(&f, 0, sizeof(f));
    f.u0 = 0, f.u1 = 9999;                        /* 音量键按着也不看 */
    CHECK(!run(&f, &o), "没按电源键不显示");
    CHECK(f.reads == 1 && f.first_which == GK3_KEY_POWER && f.sleeps == 0 && o.waited_ms == 0,
          "没按电源键：只读一次电源键、不等待（reads %u which %u sleeps %u）", f.reads, f.first_which, f.sleeps);

    /* 电源键与音量键同时按着：显示，不等待 */
    memset(&f, 0, sizeof(f));
    f.p1 = 9999, f.d1 = 9999;
    CHECK(run(&f, &o) && o.power && o.down && !o.up && f.sleeps == 0 && o.waited_ms == 0, "电源键 + 音量下：立刻显示");
    memset(&f, 0, sizeof(f));
    f.p1 = 9999, f.u1 = 9999;
    CHECK(run(&f, &o) && o.up && f.reads == 2 && f.sleeps == 0, "电源键 + 音量上：立刻显示");

    /* 只按电源键，500 ms 时按下音量上：显示，等了约 500 ms */
    memset(&f, 0, sizeof(f));
    f.p1 = 9999, f.u0 = 500, f.u1 = 9999;
    CHECK(run(&f, &o) && o.up, "2 秒内按下音量键：显示");
    CHECK(o.waited_ms >= 500 && o.waited_ms <= 510 && f.sleeps == 50, "等到音量键按下为止（waited %u ms，sleeps %u）",
          o.waited_ms, f.sleeps);

    /* 只按电源键，300 ms 时松开：不显示，立刻继续 */
    memset(&f, 0, sizeof(f));
    f.p1 = 300;
    CHECK(!run(&f, &o) && o.power, "电源键提前松开：不显示");
    CHECK(o.waited_ms == 300 && f.sleeps == 30, "松开就停（waited %u ms）", o.waited_ms);

    /* 只按电源键 3 秒、没有音量键：2000 ms 后不显示 */
    memset(&f, 0, sizeof(f));
    f.p1 = 3000;
    CHECK(!run(&f, &o), "超时不显示");
    CHECK(o.waited_ms == 2000 && f.sleeps == 200, "最多等 2000 ms、每 10 ms 一次（waited %u ms，sleeps %u）",
          o.waited_ms, f.sleeps);
    /* 正好在 2000 ms 按下音量键：最后一次读到它 */
    memset(&f, 0, sizeof(f));
    f.p1 = 9999, f.d0 = 2000, f.d1 = 9999;
    CHECK(run(&f, &o) && o.down && o.waited_ms == 2000, "第 2000 ms 那一次读到音量下也算");
    memset(&f, 0, sizeof(f));
    f.p1 = 9999, f.d0 = 2010, f.d1 = 9999;
    CHECK(!run(&f, &o) && f.sleeps == 200, "2000 ms 之后才按的不算");

    /* 读键出错（调用方按"没按"报）：不显示、不等待 */
    memset(&f, 0, sizeof(f));
    f.p1 = 9999, f.u1 = 9999, f.fail = true;
    CHECK(!run(&f, &o) && f.reads == 1 && f.sleeps == 0, "读键失败按没按：不显示、不等待");

    /* 时钟不走：最多读 200 次就停，不会卡住开机 */
    memset(&f, 0, sizeof(f));
    f.p1 = 9999, f.frozen = true;
    CHECK(!run(&f, &o) && f.sleeps == 200 && f.reads == 202, "时钟不走也只等 200 次（sleeps %u reads %u）", f.sleeps,
          f.reads);
}
