/* gk3boot 的启动菜单（docs/single-entry.md §3）。只管画面与输入，选了之后怎么做由 gk3boot.c 决定。
 *
 * 唤起方式是"开机时按住音量键"：gk3boot 读一次 PMIC 上音量键此刻的电平（约 13 µs），不按就零延迟照常启动。
 * 不用按下事件，是因为固件不会把 Logo 期间按的键留到 gk3boot 读（12-09 实测），窗口只剩 gk3boot 自己的几百毫秒。 */
#ifndef GK3BOOT_MENU_H
#define GK3BOOT_MENU_H

#include "gk3efi.h"

typedef enum {
    GK3_PICK_ANDROID,
    GK3_PICK_RECOVERY,
    GK3_PICK_FASTBOOT,
    GK3_PICK_WINDOWS,
    GK3_PICK_SDBOOT,           /* 回 systemd-boot 菜单 */
    GK3_PICK_POWEROFF,
    GK3_PICK_COUNT
} gk3_pick;

#define GK3_PICK_BIT(p) (1u << (p))

const char *gk3_pick_name(gk3_pick p);

/* 此刻有没有按住任一音量键 */
bool gk3_menu_held(void);

/* 画菜单（items 是 GK3_PICK_BIT 的组合）、等用户选，选定后清成黑屏返回。没有 GOP 时返回 GK3_PICK_ANDROID。
 * touch_map：触摸坐标到屏幕的映射（bit0 交换 x/y，bit1 翻转 x，bit2 翻转 y，在交换之后）；
 * debug：屏幕底部显示每次触摸的原始坐标（校准 touch_map 用） */
gk3_pick gk3_menu_run(unsigned items, unsigned touch_map, bool debug);

#endif
