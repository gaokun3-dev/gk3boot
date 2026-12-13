/*
 * gk3keys —— 电源键与两个音量键此刻的电平（读 PMIC，不用按键事件：固件不会把开机 Logo 期间按的键留给我们）。
 *
 * 读法照固件 ButtonsDxe（BIOS 2.16，5bd181db-…）的状态快照函数（RVA 0x3c50）：
 *   电源键  PwrOn 协议（9ba45b66-efa4-441c-a3e4-ed2224786be2）接口偏移 0x18 的函数，参数 (0, 0, &on)，on 非 0 = 按下
 *   音量下  同一函数，参数 (0, 1, &on)（RESIN）
 *   音量上  PmicGpio 协议（4bc5c6d7-4ca4-8835-d1bc-d29cc2025d4a）接口偏移 0x38 的函数，参数 (1, 5, 0, &val)，val != 1 = 按下
 * 12-09 用 gk3probe.pon 上机核对过两个音量键（各自、同时按住都读得对，一次约 13 µs）。12-13 同样核对了电源键：
 * 读到的是实时电平，不是锁存值（只在按住期间为 1；探针开始时为 0，开机那一按已经松开）；同时按住电源键与音量下
 * 约 3 秒，没有引起复位或关机。
 * 找不到协议或函数返回错误时，该键按"没按"处理。
 */
#ifndef GK3KEYS_H
#define GK3KEYS_H

#include "gk3efi.h"

/* 只读 which 里的键（GK3_KEY_POWER / UP / DOWN，定义在 gk3core.h：libgk3core 的触发判定 gk3_keys_menu 也用），
 * 返回其中按下的那些。 */
unsigned gk3_keys_read(unsigned which);

#endif
