/* gk3boot 的启动菜单（docs/single-entry.md §3，规格 8.3–8.6）。只管画面与输入，选了之后怎么做由 gk3boot.c 决定。
 *
 * 两种：开机时按着电源键再按音量键调出的菜单（规格 8.2；按键电平由 efi/lib/gk3keys.c 读，判定在 libgk3core 的
 * gk3_keys_menu），与 Android 无法启动时的 fail-open 菜单（标题换成"无法启动 Android"，下面列出原因，规格 8.6）。 */
#ifndef GK3BOOT_MENU_H
#define GK3BOOT_MENU_H

#include "gk3efi.h"

typedef enum {
    GK3_PICK_ANDROID,
    GK3_PICK_RECOVERY,
    GK3_PICK_FASTBOOT,
    GK3_PICK_FOX,              /* 第三方 Recovery（\EFI\gk3recovery\ramdisk.img） */
    GK3_PICK_OTHER,            /* 其他系统：LoaderConfigTimeoutOneShot=menu-force 后冷复位，外层显示菜单 */
    GK3_PICK_POWEROFF,
    GK3_PICK_COUNT
} gk3_pick;

#define GK3_PICK_BIT(p) (1u << (p))
#define GK3_MENU_IDLE_SEC 300u     /* 连续这么久没有输入就关机（规格 8.4 第 7 步） */

const char *gk3_pick_name(gk3_pick p);

typedef struct {
    unsigned items;            /* GK3_PICK_BIT 的组合：按当时状态可用的项 */
    unsigned touch_map;        /* 触摸坐标到屏幕的映射（bit0 交换 x/y，bit1 翻转 x，bit2 翻转 y，在交换之后） */
    bool debug;                /* 屏幕底部显示每次触摸的原始坐标（校准 touch_map 用） */
    const char *reason;        /* 非 NULL = fail-open 菜单：标题换成"无法启动 Android"，原因（ASCII）按屏宽折行、最多 4 行 */
    bool var_failed;           /* 上一次选"其他系统"时写变量失败：菜单上方显示这一条 */
} gk3_menu_req;

typedef enum {
    GK3_MENU_PICKED = 0,       /* *pick 是选中的项 */
    GK3_MENU_NO_GOP,           /* 没有 GOP，什么也没画 */
    GK3_MENU_IDLE,             /* 连续 GK3_MENU_IDLE_SEC 秒没有输入，已清屏 */
} gk3_menu_end;

/* 画菜单、关掉看门狗，启动触摸；等三个键都松开（最多 10 秒）、清空 ConIn、记下触摸的基准，然后才接受输入
 * （音量键移动，电源键 / 回车 / 空格确认，触摸点选）。选定后清成黑屏返回。看门狗由调用方重设。
 * 画出后同时停止 EC 的开机看门狗（gk3ecwdt.h），之后不再武装。 */
gk3_menu_end gk3_menu_run(const gk3_menu_req *req, gk3_pick *pick);

#endif
