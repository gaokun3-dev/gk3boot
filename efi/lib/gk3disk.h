/*
 * gk3disk —— 第一级与第二级共用的找盘规则：自己 ESP 所在的整盘、主 GPT、按名字唯一的分区与分区内的字节读写。
 *
 * 整盘 = 自己 ESP 的设备路径去掉 HD 节点（前缀 + 结束节点）、不是逻辑分区的那个 BlockIo，必须恰好一个；
 * GPT 只信主表（gk3_gpt_read）；ESP 的 HD 节点（分区号与 PARTUUID）必须对得上这张表，免得设备路径的前缀
 * 把我们带到别的盘上去。
 *
 * 失败一律返回原因串（静态缓冲，ASCII），由调用方决定怎么处理（第二级 fail-open，第一级按"读不了 misc"）。
 * 细节行用 gk3_logd 记进内存日志；程序没有 gk3_log_init 时（第一级）什么也不记、不上屏幕。
 */
#ifndef GK3DISK_H
#define GK3DISK_H

#include "gk3efi.h"

typedef struct {
    EFI_BLOCK_IO_PROTOCOL *bio;
    gk3_bio_ctx ctx;
    gk3_blk dev;
    gk3_gpt gpt;
    uint8_t *entries;          /* 主 GPT 的表（整页分配，gk3_gpt 里的 entries 指向它） */
    size_t entries_len;
    const EFI_DEVICE_PATH_PROTOCOL *hd; /* 自己 ESP 设备路径里的 HD 节点 */
    uint32_t esp_index;        /* 自己 ESP 的分区号（1 起），gk3_disk_check_esp 之后有效 */
    char esp_uuid[37];         /* 自己 ESP 的 PARTUUID（执行端 cmdline 的 gk3.esp），gk3_disk_check_esp 之后有效 */
} gk3_disk;

/* 找整盘并读主 GPT。esp 是自己 ESP 的句柄（LoadedImage->DeviceHandle）。writable：给写回调（只有要写 misc 的
 * 程序给：第二级的动作模式、第一级）；否则 write / flush 为 NULL。成功返回 NULL。 */
const char *gk3_disk_open(gk3_disk *d, EFI_HANDLE esp, bool writable);
/* 自己的 ESP 在这张表里对得上吗：HD 节点是 GPT 签名、分区号所指的表项存在、PARTUUID 相同。对上了填 esp_index、
 * esp_uuid 并返回 NULL。 */
const char *gk3_disk_check_esp(gk3_disk *d);

/* 一个分区（按名字唯一查到的）与读写它用的两块 scratch */
typedef struct {
    gk3_gpt_part p;
    uint64_t blocks;
    uint8_t *scratch;          /* 两块（gk3_blk_write_bytes_verify 用），gk3_disk_part_open 分配 */
} gk3_part;

/* 按名字唯一查分区（0 个、多个都算失败）并分配 scratch。成功返回 NULL。 */
const char *gk3_disk_part_open(const gk3_disk *d, const char *name, gk3_part *p);
/* 读分区内 [off, off+len)（不必对齐） */
gk3_err gk3_part_read(const gk3_disk *d, const gk3_part *p, uint64_t off, void *out, size_t len);
/* 写分区内 [off, off+len)：写后逐块读回（gk3_blk_write_bytes_verify），再按字节读进 back（len 字节）与 data 比对 */
gk3_err gk3_part_write(const gk3_disk *d, const gk3_part *p, uint64_t off, const void *data, size_t len, void *back);

#endif
