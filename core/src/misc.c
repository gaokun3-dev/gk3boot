/* libgk3core：安装器写进 misc 的初始状态（见 gk3core.h 的 gk3_misc_build_install）。 */
#include "gk3core.h"

gk3_err gk3_misc_build_install(uint8_t head[GK3_MISC_INIT_HEAD_SIZE], uint8_t rec[GK3_REC_SIZE], unsigned slot,
                               const char *s2ver)
{
    if (slot > 1 || (s2ver && !gk3_s2_ver_ok(s2ver)))
        return GK3_EINVAL;
    gk3_memset(head, 0, GK3_MISC_INIT_HEAD_SIZE);
    gk3_bcab_init_install(head + GK3_MISC_BCAB_OFF, slot);
    gk3_rec_init(rec);
    gk3_rec_migrate(rec, head /* 全零的 BCB */, GK3_DISPATCH_VER);
    if (s2ver) {
        /* 安装器装入的版本就是当前版本；没有试启动 */
        gk3_s2rec s;
        gk3_memset(&s, 0, sizeof(s));
        s.trial_slot = GK3_S2_SLOT_ANY;
        gk3_memcpy(s.cur_ver, s2ver, gk3_strnlen(s2ver, GK3_S2_VER_MAX));
        gk3_rec_s2_put(rec, &s);
    }
    gk3_rec_seal(rec);
    /* 自己造的都不过 = 库坏了 */
    if (gk3_bcab_validate(head + GK3_MISC_BCAB_OFF) || gk3_rec_validate(rec))
        return GK3_ECRC;
    return GK3_OK;
}
