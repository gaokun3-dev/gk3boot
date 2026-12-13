/*
 * gk3ecwdt —— 停止 EC 的开机看门狗（EC 命令 0x55 op 3，帧与回包校验在 libgk3core 的 core/src/ecwdt.c）。
 *
 * 固件每次开机以 60 秒武装它，从内部存储启动时只在 ExitBootServices 时停止；到期后平板先收到一次电源键事件（扫描码
 * 0x0102，菜单把它当作确认），随后关机再开机（调查见工作区 experiments/ec-boot-watchdog-20261213/REPORT.md）。第二级在等人处理的
 * 状态里停止它，之后不再武装：按键调出的菜单与 fail-open 菜单画出后（efi/boot/menu.c），以及没有 GOP 的 fail-open
 * 在 60 秒关机之前（efi/boot/gk3boot.c）。fail-open 不停的话，没人操作时每约 60 秒重启一次。
 *
 * 传输照固件 HwEcLib：高通 I2C 协议（b27ae8b1-3e10-4d07-ab5c-eb9a6dc6fa8f，接口版本 0x10000）的实例 16，
 * 每次尝试 Open / Transfer（写 6 字节、读 4 字节）/ Close；重试（最多 3 次、间隔 20 ms）与回包校验在 libgk3core 的
 * gk3_ec_wdt_send。
 * Transfer 内部会 RaiseTPL(TPL_CALLBACK)，只能在 TPL_CALLBACK 及以下调用（菜单循环在 TPL_APPLICATION）。
 */
#ifndef GK3ECWDT_H
#define GK3ECWDT_H

#include "gk3efi.h"

/* 只发一次：第一次调用之后再调用什么也不做，返回第一次的结果。没有华为的触摸启动协议（不是 gaokun3 的固件）
 * 时不发，返回 EFI_UNSUPPORTED；没有高通 I2C 协议或接口版本不认识时返回 EFI_NOT_FOUND / EFI_UNSUPPORTED；
 * EC 回包校验失败返回 EFI_DEVICE_ERROR 或 EFI_CRC_ERROR。结果用 gk3_logd 记一行（不上屏幕）。 */
EFI_STATUS gk3_ec_wdt_stop(void);

#endif
