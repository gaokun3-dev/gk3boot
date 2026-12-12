/* libgk3core：开机时要不要显示 gk3boot 的菜单（规格 8.2）。
 *
 * 纯函数：读键（PMIC 电平，第二级的 efi/lib/gk3keys.c）、取时间、延时都由调用方以回调给出，主机单测
 * test/test_keys.c 用假的时间线测。规则：
 *   电源键没按着 → 不显示（不等待、不再读音量键或任何别的东西：正常开机零等待）；
 *   电源键与任一音量键都按着 → 显示；
 *   只有电源键按着 → 每 10 ms 读一次、最多 2000 ms：任一音量键按下 → 显示；电源键松开 → 不显示（立刻继续启动）；
 *   到 2000 ms 仍没有音量键 → 不显示。
 * 读键出错由调用方按"没按"报（规格 8.2）。计时坏了（时间不走）也不会卡住：最多读 2000 / 10 次。 */
#include "gk3core.h"

bool gk3_keys_menu(const gk3_keys_io *io, gk3_keys_out *out)
{
    unsigned k;
    uint64_t t0;

    out->menu = false;
    out->power = out->up = out->down = false;
    out->waited_ms = 0;
    k = io->read(io->ctx, GK3_KEY_POWER);
    out->power = (k & GK3_KEY_POWER) != 0;
    if (!out->power)
        return false;
    k = io->read(io->ctx, GK3_KEY_UP | GK3_KEY_DOWN);
    out->up = (k & GK3_KEY_UP) != 0;
    out->down = (k & GK3_KEY_DOWN) != 0;
    if (out->up || out->down) {
        out->menu = true;
        return true;
    }
    t0 = io->now_ms(io->ctx);
    for (unsigned i = 0; i < GK3_KEYS_WAIT_MS / GK3_KEYS_POLL_MS; i++) {
        uint64_t el = io->now_ms(io->ctx) - t0;
        if (el >= GK3_KEYS_WAIT_MS)
            break;
        io->sleep_ms(io->ctx, GK3_KEYS_POLL_MS);
        k = io->read(io->ctx, GK3_KEY_POWER | GK3_KEY_UP | GK3_KEY_DOWN);
        el = io->now_ms(io->ctx) - t0;
        out->waited_ms = el > 0xffffffffu ? 0xffffffffu : (uint32_t)el;
        out->up = (k & GK3_KEY_UP) != 0;
        out->down = (k & GK3_KEY_DOWN) != 0;
        if (out->up || out->down) {
            out->menu = true;
            return true;
        }
        if (!(k & GK3_KEY_POWER))
            return false;               /* 电源键松开：立刻继续启动 */
    }
    return false;
}
