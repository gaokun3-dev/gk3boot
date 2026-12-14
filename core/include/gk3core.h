/*
 * libgk3core —— 统一启动入口（README.md）的决策核心。
 *
 * 同一份代码编进 gk3boot.efi（UEFI，无 libc）、执行端 gk3-fastbootd（静态 Linux）、
 * 主机测试和 gk3-misc CLI。约束：
 *   - freestanding C11：只用 <stdint.h> <stddef.h> <stdbool.h>，不分配内存、不调 libc；
 *     缓冲区一律由调用方给（UEFI 侧用 AllocatePool，Linux 侧用栈或 malloc）。
 *   - 盘上格式一律按字节、小端显式读写，不用位域、不靠结构体布局 —— 位域布局是编译器的事，
 *     盘上格式不能跟着编译器走。
 *   - 所有"写"都只改调用方的缓冲区；刷写、读回比对由 gk3_blk_* 的回调做（写前算 CRC、写后读回）。
 *
 * 出处约定：引用的 AOSP 源码以 scripts/clone-refs.sh 钉住的提交为准：
 *   hardware/interfaces 1a56e38（refs/aosp-hardware-interfaces）、
 *   GBL gbl-mainline e8577449（refs/gbl）、
 *   bootable/recovery lineage-23.0（refs/lineage-bootable-recovery）。
 *   crDroid 真实树（构建机 ~/crdroid）2026-10-05 已核对 bootloader_control 布局、BOOT_CTRL_MAGIC、
 *   misc 偏移常量与上述一致。
 */
#ifndef GK3CORE_H
#define GK3CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ 错误码 */

typedef enum {
    GK3_OK = 0,
    GK3_EIO,        /* 回调读写失败 */
    GK3_EINVAL,     /* 参数不对 */
    GK3_EMAGIC,     /* 魔数不对 */
    GK3_EVERSION,   /* 版本不认识 */
    GK3_ECRC,       /* CRC 不对 */
    GK3_ERANGE,     /* 偏移 / 长度越界（含算术溢出） */
    GK3_ENOENT,     /* 按名字找不到 */
    GK3_EDUP,       /* 名字重复 —— 有歧义就不能用 */
    GK3_ENOSPC,     /* 调用方给的缓冲区不够 */
    GK3_EVERIFY,    /* 写后读回不一致 */
    GK3_ESLOTS,     /* nb_slot 不是 2 */
} gk3_err;

const char *gk3_strerror(gk3_err e);

/* ------------------------------------------------------------------ 小工具（freestanding） */

void gk3_memcpy(void *dst, const void *src, size_t n);
void gk3_memset(void *dst, int c, size_t n);
int gk3_memcmp(const void *a, const void *b, size_t n);
size_t gk3_strnlen(const char *s, size_t max);
bool gk3_is_zero(const void *p, size_t n);

uint16_t gk3_le16(const uint8_t *p);
uint32_t gk3_le32(const uint8_t *p);
uint64_t gk3_le64(const uint8_t *p);
void gk3_put_le16(uint8_t *p, uint16_t v);
void gk3_put_le32(uint8_t *p, uint32_t v);
void gk3_put_le64(uint8_t *p, uint64_t v);

/* CRC-32/ISO-HDLC（zlib crc32，多项式 0xEDB88320 反射，初值与终值异或 0xFFFFFFFF）。
 * 与 libboot_control.cpp 的 CRC32()、GPT 规范、GBL crc32fast 是同一个算法。
 * 链式用法：crc = gk3_crc32(0, a, n); crc = gk3_crc32(crc, b, m); */
uint32_t gk3_crc32(uint32_t crc, const void *buf, size_t len);

/* SHA-1（FIPS 180-4），只用于 boot.img 头里的 id 校验（mkbootimg 的约定），不作安全用途。 */
typedef struct {
    uint32_t h[5];
    uint64_t len;
    uint8_t buf[64];
    uint32_t fill;
} gk3_sha1_ctx;
void gk3_sha1_init(gk3_sha1_ctx *c);
void gk3_sha1_update(gk3_sha1_ctx *c, const void *data, size_t len);
void gk3_sha1_final(gk3_sha1_ctx *c, uint8_t out[20]);

/* ------------------------------------------------------------------ 块设备抽象 */

/* UEFI 侧包 EFI_BLOCK_IO_PROTOCOL，Linux 侧包 pread/pwrite + fsync，测试里包内存。
 * read/write 以块为单位；返回 0 成功。write / flush 可以为 NULL（只读设备）。 */
typedef struct gk3_blk {
    void *ctx;
    uint32_t block_size;            /* 512 或 4096 */
    uint64_t num_blocks;
    int (*read)(void *ctx, uint64_t lba, uint32_t count, void *buf);
    int (*write)(void *ctx, uint64_t lba, uint32_t count, const void *buf);
    int (*flush)(void *ctx);
} gk3_blk;

/* 读分区内 [off, off+len) 的字节，off/len 不必对齐。scratch ≥ 一个块。 */
gk3_err gk3_blk_read_bytes(const gk3_blk *dev, uint64_t part_first_lba, uint64_t part_blocks,
                           uint64_t off, void *out, size_t len, void *scratch, size_t scratch_len);

/* 读-改-写：把 data 写到分区内 off 处（不必对齐，首尾块先读出来补齐），flush 后逐块读回比对。
 * 读回不一致返回 GK3_EVERIFY。scratch ≥ 两个块。 */
gk3_err gk3_blk_write_bytes_verify(const gk3_blk *dev, uint64_t part_first_lba, uint64_t part_blocks,
                                   uint64_t off, const void *data, size_t len,
                                   void *scratch, size_t scratch_len);

/* ------------------------------------------------------------------ GPT（只信主表） */

#define GK3_GPT_NAME_CHARS 36

typedef struct {
    uint8_t type_guid[16];          /* 盘上字节序（mixed-endian），原样 */
    uint8_t part_guid[16];
    uint64_t first_lba;
    uint64_t last_lba;              /* 含 */
    uint64_t attrs;
    uint32_t index;                 /* 1 起，与 Linux 的 pN 一致 */
    char name[GK3_GPT_NAME_CHARS + 1]; /* 只收纯 ASCII 名字；含非 ASCII 的名字这里记成空串，不参与查找 */
} gk3_gpt_part;

typedef struct {
    uint32_t block_size;
    uint64_t my_lba, alt_lba, first_usable, last_usable, entries_lba;
    uint32_t num_entries, entry_size;
    uint8_t disk_guid[16];
    const uint8_t *entries;         /* 指向调用方的 entries 缓冲区 */
} gk3_gpt;

/* 解析主 GPT：hdr_block 是 LBA 1 的一整块；entries 是从 entries_lba 起读出的表
 * （长度 ≥ num_entries*entry_size，可先调 gk3_gpt_parse_header 得到要读多少）。
 * 校验：签名、revision 1.0、header_size ∈ [92, min(block_size,512)]、头 CRC、my_lba==1、
 *       usable 区间、表项大小 128·2^n、表 CRC、表不压 usable 区。备份表不读不修（GPT 只读、只信主表）。
 * gk3_gpt 里的 entries 指针指回调用方的缓冲区，用完之前别释放。 */
gk3_err gk3_gpt_parse_header(const uint8_t *hdr_block, uint32_t block_size, gk3_gpt *out);
gk3_err gk3_gpt_parse_mem(const uint8_t *hdr_block, uint32_t block_size, const uint8_t *entries,
                          size_t entries_len, gk3_gpt *out);
/* 从块设备一步读完：entries_buf 至少 num_entries*entry_size 向上取整到块。 */
gk3_err gk3_gpt_read(const gk3_blk *dev, gk3_gpt *out, uint8_t *hdr_scratch,
                     uint8_t *entries_buf, size_t entries_buf_len);

uint32_t gk3_gpt_count(const gk3_gpt *g);                  /* 已用表项数（type 非零） */
gk3_err gk3_gpt_get(const gk3_gpt *g, uint32_t i, gk3_gpt_part *out); /* 第 i 个表项（0 起，含空项→ENOENT） */
/* 按名字唯一查找（大小写敏感、精确匹配）：0 个 → ENOENT，≥2 个 → EDUP。
 * 名字超出 usable 区或 first>last 的表项算坏表（ERANGE）。 */
gk3_err gk3_gpt_find(const gk3_gpt *g, const char *name, gk3_gpt_part *out);
/* 一组名字每个都恰好一个；失败时 *bad 指向出问题的那个名字。 */
gk3_err gk3_gpt_require_unique(const gk3_gpt *g, const char *const *names, size_t n, const char **bad);
/* GUID → "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx"（小写，37 字节含 NUL） */
void gk3_guid_str(const uint8_t g[16], char out[37]);

/* ------------------------------------------------------------------ misc 布局 */

/* bootable/recovery bootloader_message.h 的 misc 空间划分（*_OFFSET_IN_MISC；本机未设 BOARD_RECOVERY_BLDRMSG_OFFSET，= 0） */
#define GK3_MISC_BCB_OFF        0u
#define GK3_MISC_BCB_SIZE       2048u
#define GK3_MISC_BCAB_OFF       2048u   /* offsetof(bootloader_message_ab, slot_suffix)，libboot_control.cpp 的 kBootloaderControlOffset */
#define GK3_MISC_BCAB_SIZE      32u
#define GK3_MISC_GK3_OFF        8192u   /* 在 vendor bootloader 区（2K–16K）里 */
#define GK3_MISC_GK3_SIZE       2048u
#define GK3_MISC_WIPE_OFF       16384u
#define GK3_MISC_SYSTEM_OFF     32768u  /* misc_virtual_ab_message 在系统区开头 */
#define GK3_MISC_READ_SIZE      65536u  /* 入口一次读 0–64 KiB */

/* ------------------------------------------------------------------ BCB（bootloader_message） */

/* bootloader_message.h 的 struct bootloader_message：command[32] status[32] recovery[768] stage[32] reserved[1184] */
#define GK3_BCB_COMMAND_OFF   0u
#define GK3_BCB_COMMAND_LEN   32u
#define GK3_BCB_STATUS_OFF    32u
#define GK3_BCB_RECOVERY_OFF  64u
#define GK3_BCB_RECOVERY_LEN  768u
#define GK3_BCB_STAGE_OFF     832u

typedef enum {
    GK3_BCB_NONE = 0,       /* command 为空 → 正常启动 */
    GK3_BCB_BOOTLOADER,     /* bootonce-bootloader（adb reboot bootloader） */
    GK3_BCB_FASTBOOT,       /* boot-recovery + --fastboot（init/reboot.cpp），或 boot-fastboot */
    GK3_BCB_WIPE,           /* boot-recovery + --wipe_data（设置 → 清除所有数据） */
    GK3_BCB_PROMPT_WIPE,    /* boot-recovery + --prompt_and_wipe_data（RescueParty） */
    GK3_BCB_RECOVERY,       /* 其他 boot-recovery（含无参数、--update_package、--sideload、--wipe_cache、--rescue…） */
    GK3_BCB_UNKNOWN,        /* boot-quiescent、boot-rescue、乱码、command 没有 NUL → 记录并清掉 */
} gk3_bcb_kind;

typedef struct {
    gk3_bcb_kind kind;
    char command[GK3_BCB_COMMAND_LEN + 1];  /* 原文（截到第一个 NUL；无 NUL 时 32 字节全收） */
    bool command_terminated;                /* command 字段里有 NUL */
    bool has_reason;                        /* recovery 里带 --reason= */
    uint32_t n_args;                        /* recovery 字段 "recovery\n" 之后的参数行数 */
    uint8_t digest[20];                     /* SHA-1(整个 2048 字节 BCB)，GK3 记录用它认"同一份 BCB" */
} gk3_bcb_info;

/* bcb 指向 misc 偏移 0 的 2048 字节。 */
void gk3_bcb_classify(const uint8_t *bcb, gk3_bcb_info *out);
const char *gk3_bcb_kind_name(gk3_bcb_kind k);
/* 只清 command（GBL / fastbootd 的"进入时就清"语义）。 */
void gk3_bcb_clear_command(uint8_t *bcb);
/* 整个 2048 字节清零（= recovery 的 clear_bootloader_message）。 */
void gk3_bcb_clear(uint8_t *bcb);
/* 按 update_bootloader_message_in_struct（bootloader_message.cpp）的格式写：
 * command="boot-recovery"，recovery="recovery\n" + 每个参数一行；status / stage 保留。主要给测试和执行端用。 */
gk3_err gk3_bcb_write_recovery(uint8_t *bcb, const char *const *args, size_t nargs);

/* ------------------------------------------------------------------ bootloader_control（BCAB） */

/* boot_control_definition.h 的 struct bootloader_control 与 slot_metadata（hardware/interfaces 1a56e38；crDroid 树已核对）。
 * 盘上 32 字节：
 *   0  slot_suffix[4]
 *   4  magic u32 = 0x42414342（字节 42 43 41 42）
 *   8  version u8 = 1
 *   9  u16 位：nb_slot[0:2] recovery_tries_remaining[3:5] merge_status[6:8]（跨 9、10 两字节）
 *   11 reserved0[1]
 *   12 slot_info[4]，每槽 u16：priority[0:3] tries_remaining[4:6] successful_boot[7]
 *                              verity_corrupted[8] reserved[9:15]
 *   20 reserved1[8]
 *   28 crc32_le = CRC32(前 28 字节)，小端
 * 位号与 GBL libgbl/src/slots/android.rs 中 SlotMetaData、ControlBits 的掩码 / 偏移一致。 */
#define GK3_BCAB_MAGIC   0x42414342u
#define GK3_BCAB_VERSION 1u
#define GK3_BCAB_MAX_SLOTS 4u

/* libboot_control.cpp 的 kDefaultBootAttempts、kActivePriority、kActiveTries */
#define GK3_DEFAULT_BOOT_ATTEMPTS 7u
#define GK3_ACTIVE_PRIORITY 15u
#define GK3_ACTIVE_TRIES 6u

typedef struct {
    uint8_t priority;       /* 0–15，0 = 不可启动 */
    uint8_t tries;          /* 0–7 */
    bool successful;
    bool verity_corrupted;
} gk3_slot_info;

typedef enum {
    GK3_MERGE_NONE = 0, GK3_MERGE_UNKNOWN = 1, GK3_MERGE_SNAPSHOTTED = 2,
    GK3_MERGE_MERGING = 3, GK3_MERGE_CANCELLED = 4,
} gk3_merge_status;  /* IBootControl 1.1 MergeStatus */

/* 校验：magic、version==1、CRC、nb_slot==2。CRC 在 version 之后查，
 * 所以返回值能分出是哪一项坏了。 */
gk3_err gk3_bcab_validate(const uint8_t bc[32]);
uint32_t gk3_bcab_crc(const uint8_t bc[32]);
void gk3_bcab_update_crc(uint8_t bc[32]);
uint8_t gk3_bcab_nb_slot(const uint8_t bc[32]);
uint8_t gk3_bcab_merge_status(const uint8_t bc[32]);
uint8_t gk3_bcab_recovery_tries(const uint8_t bc[32]);
void gk3_bcab_get_slot(const uint8_t bc[32], unsigned slot, gk3_slot_info *out);
/* 只改这一槽的这些位，其余位（reserved 等）原样保留；不重算 CRC。 */
void gk3_bcab_set_slot(uint8_t bc[32], unsigned slot, const gk3_slot_info *in);

/* —— libboot_control 原语（逐字节对拍 test_upstream.cpp）；都会重算 CRC —— */
/* SetActiveBootSlot：其他槽 ≥15 的降到 14；目标槽 15/6；目标 != current 时清 verity_corrupted。 */
gk3_err gk3_bcab_set_active(uint8_t bc[32], unsigned slot, unsigned current_slot);
/* MarkBootSuccessful：successful=1、tries=1。 */
gk3_err gk3_bcab_mark_successful(uint8_t bc[32], unsigned slot);
/* SetSlotAsUnbootable：successful=0、tries=0。 */
gk3_err gk3_bcab_set_unbootable(uint8_t bc[32], unsigned slot);
/* InitDefaultBootloaderControl：CRC 坏时 HAL 重建的那份；nb_slot 由调用方给（HAL 是 stat boot_x 数出来的）。 */
void gk3_bcab_init_default(uint8_t bc[32], unsigned current_slot, unsigned nb_slot);
/* 安装器初始化：目标槽 15/6/未成功，另一槽 0/0；nb_slot=2，suffix=目标槽。 */
void gk3_bcab_init_install(uint8_t bc[32], unsigned slot);

/* —— 入口侧：选槽与扣 tries（README §5.2，选法按 GBL slots/android.rs 的 get_boot_target 与 mark_boot_attempt） —— */

/* 可启动 = priority>0 且 (tries>0 或 successful)。
 * ⚠️ 与 GBL 差一点：GBL 不看 priority（priority 0 但 tries>0 的槽它也会选）；
 *    boot_control_definition.h 中 slot_metadata.priority 的注释写明 "0 the slot is unbootable"，这里从严。 */
bool gk3_slot_bootable(const gk3_slot_info *s);

typedef enum {
    GK3_SEL_BOOT = 0,       /* 启动 slot */
    GK3_SEL_BCAB_INVALID,   /* BCAB 坏：不写，按 hint 启动（slot = hint） */
    GK3_SEL_NOSLOT,         /* 两槽都不可启动 → 执行端 why=noslot */
    GK3_SEL_MERGING,        /* MERGING 且 active 槽不可启动 → 不回落，执行端 why=merging */
} gk3_sel_kind;

typedef struct {
    gk3_sel_kind kind;
    gk3_err bcab_err;       /* kind==BCAB_INVALID 时是哪一项坏了 */
    unsigned slot;          /* 要启动的槽（0=_a 1=_b） */
    unsigned active;        /* priority 最高的槽（不论可否启动）；slot != active ⇒ 回落 */
    bool fallback;          /* 因 active 不可启动而换了槽 → event=fallback */
    bool decremented;       /* 扣了 tries，调用方要把 bc 写回 misc（写后读回） */
    uint8_t tries_before, tries_after;
} gk3_sel;

/* bc 就地修改（只有 decremented 时才改，且只改该槽 tries + CRC）。
 * merge_status 取自 virtual_ab 消息（gk3_vab_*），已按 source_slot 规则处理过的那个值。 */
void gk3_select_slot(uint8_t bc[32], unsigned hint, uint8_t merge_status, gk3_sel *out);

/* ------------------------------------------------------------------ virtual_ab（只读） */

/* bootloader_message.h 的 struct misc_virtual_ab_message 与 MISC_VIRTUAL_AB_*：version u8 / magic u32 / merge_status u8 / source_slot u8 / reserved[57] */
#define GK3_VAB_MAGIC   0x56740AB0u
#define GK3_VAB_VERSION 2u

typedef struct {
    bool valid;             /* version==2 且 magic 对 */
    uint8_t version;
    uint32_t magic;
    uint8_t merge_status;
    uint8_t source_slot;
} gk3_vab;

/* msg 指向 misc 偏移 32 KiB 的 64 字节 */
void gk3_vab_parse(const uint8_t *msg, gk3_vab *out);
/* libboot_control.cpp 的 GetMiscVirtualAbMergeStatus：SNAPSHOTTED 且 current_slot==source_slot 视为 NONE；无效消息视为 UNKNOWN。 */
uint8_t gk3_vab_effective(const gk3_vab *v, unsigned current_slot);

/* ------------------------------------------------------------------ GK3 记录（misc 8 KiB，README §3.3） */

/* v1 的字节布局（另见 README.md）。2048 字节：
 *   0    magic "GK3R"（u32 0x52334B47）
 *   4    version u16 = 1
 *   6    size u16 = 2048
 *   8    flags u32：bit0 已迁移；bit1 回落中；bit2 clean_poweroff（停用，位置保留：旧的"关机后转去 Windows"）
 *   12   dispatch_ver u32：迁移时的"分派版本"
 *   16   seq u32：事件序号计数
 *   20   boot_streak u8：连续未完成启动（入口 +1，开机完成清零）
 *   21   next_kind u8（停用，位置保留）：旧的双系统一次性意图，取值 0=none 1=sdboot-menu 2=slot 3=windows
 *   22   next_slot u8（停用，位置保留）
 *   23   dispatch_why u8（gk3_bcb_kind）
 *   24   dispatch_slot u8
 *   25   dispatch_count u8：同一份 BCB 连续进入次数（wipe 3 次上限）
 *   26   ev_head u8：事件环下一个写入位置
 *   27   ok_streak u8：【已确认的槽】连续未完成启动（bootloop 判据；入口维护：上一次开机完成过
 *        （boot_streak 已被 HAL 清零）就从 0 数；启动未确认的槽（扣 tries 的那条路）清零；进执行端清零）
 *   28   dispatch_digest[20]：分派时 BCB 的 SHA-1
 *   48   migrated_digest[20]：迁移时被清掉的 BCB 的 SHA-1
 *   68   migrated_command[32]：原文
 *   100  migrated_recovery[256]：原文（截断）
 *   356  bcb_seen u32（见 gk3_rec_bcb_seen）
 *   360  set_default u8（停用，位置保留）：旧的一次性"设默认系统"请求 0=无 1=windows 2=android
 *   361  default_os u8（停用，位置保留）：旧的默认系统缓存 0=未知 1=android 2=windows
 *   362  reserved[22]（全零）
 *   384  第二级版本块（384–528，布局见下面的"第二级版本块"一节；s2_magic 不对时整块视为空）
 *   529  reserved[...]（全零；v1 的老读者不看这些字节，老写者整份原样带过 ⇒ 扩字段不升版本）
 *   1024 events[GK3_EV_N]，每条 16 字节：seq u32 / code u16 / slot u8 / flags u8（bit0 已通知）/ aux u32 / reserved u32
 *   2044 crc32 u32 = CRC32(前 2044 字节)
 * 停用的字段（flags bit2、21、22、360、361；事件码 10–13）不挪作他用：除了降级期间的旧 HAL 已没有写者，
 * 第二级写记录前用 gk3_rec_clear_retired 把它们清零（旧 HAL 写入的请求因此作废），也不再有读取它们的接口。
 */
#define GK3_REC_MAGIC   0x52334B47u
#define GK3_REC_VERSION 1u
#define GK3_REC_SIZE    2048u
#define GK3_EV_N        32u

typedef enum {
    GK3_EV_NONE = 0, GK3_EV_FALLBACK, GK3_EV_BOOT_CORRUPT, GK3_EV_BCB_DROPPED,
    GK3_EV_WIPE_FAILED, GK3_EV_REFUSED_MERGING, GK3_EV_BOOTLOOP, GK3_EV_NOSLOT,
    GK3_EV_MIGRATED,
    GK3_EV_BCB_IGNORED,     /* 分派开关关着时看到一份新的非空 BCB：只记录、不消费（aux = gk3_bcb_kind） */
    /* —— 双系统；停用：不再产生，名字保留以便看旧事件 —— */
    GK3_EV_DEFAULT_RESET,   /* 10 LoaderEntryDefault 不是合法值（不是 Windows 条目 id），入口删掉了它（= 默认 Android） */
    GK3_EV_INTENT_DROPPED,  /* 11 双系统意图作废：aux 1 next=windows / 2 clean_poweroff / 3 set_default；
                             *    slot 1 Android 有待办 / 2 没有 bootmgfw.efi / 3 写变量失败 */
    GK3_EV_TO_WINDOWS,      /* 12 入口转去了 Windows：aux 1 next=windows / 2 clean_poweroff */
    GK3_EV_DEFAULT_SET,     /* 13 应 set_default 请求改了默认系统：aux 1 Android / 2 Windows，slot 0 成功 / 1 写变量失败 */
    GK3_EV_RECOVERY_LOOP,   /* 14 同一份BCB交给boot镜像里的recovery 3次仍未清除，第4次改进执行端菜单：aux = gk3_bcb_kind */
    /* —— 两级加载（第一级 + 版本目录里的第二级）—— */
    GK3_EV_S2_TRIAL_FAILED, /* 15 试启动版本失败：slot = trial_slot，aux = 原因（GK3_S2F_*）；由写 trial_state=2 的一方追加 */
    GK3_EV_S2_FALLBACK,     /* 16 第二级不是按记录直接加载的：slot = 0xFF，aux = GK3_S1W_EV_AUX(gk3.s1why)；第二级追加 */
} gk3_ev_code;

/* 事件 GK3_EV_BOOT_CORRUPT（slot = 损坏的槽）的 aux：第二级读 boot_x 时发现的内容错误（README §5.3） */
#define GK3_BOOTC_HEADER  1u  /* 头解析失败、头版本不是 2、total_size 不合理 */
#define GK3_BOOTC_ID      2u  /* 按头算出的 SHA-1(id) 与头里的不符 */
#define GK3_BOOTC_KERNEL  3u  /* 内核段不是 PE */
#define GK3_BOOTC_RAMDISK 4u  /* 没有 ramdisk */
#define GK3_BOOTC_DTB     5u  /* dtb 段不是有效的 FDT */

#define GK3_REC_F_MIGRATED    0x1u
#define GK3_REC_F_IN_FALLBACK 0x2u  /* 上一次是回落启动：回落只在"进入"的那一次记事件、写 ESP 日志 */
#define GK3_REC_F_CLEAN_POWEROFF 0x4u /* 停用：旧的"Windows 为默认时从 Android 关机"（旧 HAL 的 on shutdown 写） */
#define GK3_EVF_NOTIFIED      0x1u

typedef struct {
    uint32_t seq;
    uint16_t code;
    uint8_t slot;
    uint8_t flags;
    uint32_t aux;
} gk3_event;

/* 有效 = magic、version、size、CRC 都对。无效视为"无记录"，不影响启动。 */
gk3_err gk3_rec_validate(const uint8_t rec[GK3_REC_SIZE]);
/* 全新一份（全零 + 头），不设迁移标记。 */
void gk3_rec_init(uint8_t rec[GK3_REC_SIZE]);
void gk3_rec_seal(uint8_t rec[GK3_REC_SIZE]);           /* 重算 CRC，写盘前必调 */

uint32_t gk3_rec_flags(const uint8_t *rec);
bool gk3_rec_migrated(const uint8_t *rec);
/* 置 / 清 flags 里的一位（不碰其他位） */
void gk3_rec_set_flag(uint8_t *rec, uint32_t flag, bool on);
/* 偏移 356：分派开关关着时，上一次"看到但没消费"的那份 BCB 的 CRC32（0 = 没有）。
 * 只用来让同一份 BCB 只记一次事件 / 只写一次 ESP 日志（README §3.3）。 */
uint32_t gk3_rec_bcb_seen(const uint8_t *rec);
void gk3_rec_set_bcb_seen(uint8_t *rec, uint32_t crc);
/* 首跑迁移（README §5.2 第 4 条）：把 bcb 原文 / 摘要抄进记录、置迁移标记与分派版本、记一条 MIGRATED（BCB 非空时
 * 另记 BCB_DROPPED）。不碰 bcb 本身 —— 清 BCB 是调用方的事（gk3_bcb_clear）。 */
void gk3_rec_migrate(uint8_t *rec, const uint8_t *bcb, uint32_t dispatch_ver);
void gk3_rec_migrated_command(const uint8_t *rec, char out[33]);

uint8_t gk3_rec_boot_streak(const uint8_t *rec);
void gk3_rec_set_boot_streak(uint8_t *rec, uint8_t v);
/* +1，饱和在 255 */
uint8_t gk3_rec_inc_boot_streak(uint8_t *rec);

/* 把停用的字段清零：next_kind、next_slot、set_default、default_os 与 flags bit2（降级期间旧 HAL 写入的请求因此作废）。
 * 其余字节不动；不封签。 */
void gk3_rec_clear_retired(uint8_t *rec);

/* 安装器写进 misc 的初始状态（gk3-misc init 与两个安装器共用这一份）：
 *   head = misc 偏移 0 起的 GK3_MISC_INIT_HEAD_SIZE 字节：BCB 清零 + bootloader_control（gk3_bcab_init_install）；
 *   rec  = misc 偏移 GK3_MISC_GK3_OFF 的 GK3 记录：gk3_rec_init + 在全零 BCB 上做首跑迁移；s2ver 非 NULL 时再写
 *          第二级版本块（cur_ver = s2ver，没有试启动，trial_slot = 0xFF），最后 seal。
 * slot 0/1 是装进去的那一槽；s2ver 必须合 gk3_s2_ver_ok（不合规返回 GK3_EINVAL）。两份都用 gk3_bcab_validate /
 * gk3_rec_validate 自检过才返回 GK3_OK。 */
#define GK3_MISC_INIT_HEAD_SIZE (GK3_MISC_BCAB_OFF + GK3_MISC_BCAB_SIZE)
gk3_err gk3_misc_build_install(uint8_t head[GK3_MISC_INIT_HEAD_SIZE], uint8_t rec[GK3_REC_SIZE], unsigned slot,
                               const char *s2ver);

/* 分派计数：同一份 BCB（摘要相同）就 +1 并返回新值，不同就重置为 1。 */
uint8_t gk3_rec_dispatch_enter(uint8_t *rec, gk3_bcb_kind why, uint8_t slot, const uint8_t digest[20]);
uint8_t gk3_rec_dispatch_count(const uint8_t *rec);
gk3_bcb_kind gk3_rec_dispatch_why(const uint8_t *rec);
/* 已确认槽的连续未完成启动（偏移 27）。boot_streak 的问题：OTA 新槽 6 次 tries 也会把它推过阈值，
 * 而那 6 次本该由 tries 自动回滚；bootloop 只管"已确认的槽之后反复起不来"，所以另记一个。 */
uint8_t gk3_rec_ok_streak(const uint8_t *rec);
void gk3_rec_set_ok_streak(uint8_t *rec, uint8_t v);
void gk3_rec_dispatch_digest(const uint8_t *rec, uint8_t out[20]);
void gk3_rec_dispatch_reset(uint8_t *rec);

/* ------------------------------------------------------------------ BCB 分派（README §5.2 第 4 条），只决定、不写盘 */

#define GK3_DISPATCH_VER     1u     /* 迁移标记里记的"分派版本"；打开分派的那一版入口用它 */
#define GK3_WIPE_MAX_ENTRIES 3u     /* 同一份 wipe BCB 进执行端的上限，超过 → 入口自己清、event=wipe_failed */
#define GK3_BOOTLOOP_THRESHOLD 5u   /* 已确认的槽连续这么多次没走到开机完成 → 下一次进执行端菜单 why=bootloop */
#define GK3_RECOVERY_MAX_ENTRIES 3u /* 同一份BCB交给recovery的上限，超过 → 先清BCB、进执行端菜单why=recovery_loop */

typedef enum {
    GK3_DISP_NONE = 0,      /* BCB 空：正常启动（若有旧的分派计数就清掉） */
    GK3_DISP_MIGRATE,       /* 还没迁移：只清 BCB、不执行，置迁移标记 */
    GK3_DISP_CLEAR,         /* boot-quiescent / boot-rescue / 乱码：原文记进 GK3、清掉、正常启动 */
    GK3_DISP_EXECUTOR,      /* 进执行端，why = kind */
    GK3_DISP_WIPE_CAP,      /* 同一份 wipe BCB 已进入 3 次仍没被清：入口自己清、event=wipe_failed、正常启动 */
    GK3_DISP_RECOVERY,      /* boot镜像带recovery（BOARD_USES_RECOVERY_AS_BOOT）：不加force_normal_boot启动它，
                             * BCB留给recovery处理、清除（AOSP的语义）；不扣tries、不计boot_streak */
    GK3_DISP_RECOVERY_LOOP, /* 同一份BCB已交给recovery 3次仍没被清：先清BCB、进执行端菜单（why=recovery_loop） */
} gk3_disp_action;

typedef struct {
    gk3_disp_action action;
    gk3_bcb_kind why;
    bool clear_bcb_first;       /* bootloader / fastboot / recovery：进执行端之前先把整份 BCB 清掉写回（GBL 的"先清再进"语义，
                                 * 执行端坏了 / 崩了也不会循环；= fastbootd 进入时的 clear_bootloader_message）。
                                 * wipe / prompt_wipe 不清：要留给执行端核对、擦完再清（可重入） */
    uint8_t count;              /* EXECUTOR / WIPE_CAP：这份 BCB 第几次进入（gk3_rec_dispatch_enter 之后的值） */
} gk3_disp_plan;

/* 按 README §5.2 第 4 条决定这份 BCB 怎么处理。rec 必须是有效记录（无效时调用方先 gk3_rec_init）；
 * EXECUTOR / WIPE_CAP / RECOVERY / RECOVERY_LOOP分支会调gk3_rec_dispatch_enter改rec里的分派计数，NONE分支会清掉旧计数 ——
 * 改的都只是调用方的缓冲区，写不写回由调用方定。不碰BCB本身。
 * recovery：boot_<slot>的ramdisk带recovery（gk3_ramdisk_scan见到GK3_RD_FIRST_STAGE与GK3_RD_RECOVERY）。
 * 为true时boot-recovery、--wipe_data、--prompt_and_wipe_data交给recovery（最多GK3_RECOVERY_MAX_ENTRIES次）；
 * 为false时照旧进执行端。
 * bootonce-bootloader与--fastboot不论哪种都进执行端。 */
void gk3_dispatch_plan(const gk3_bcb_info *bi, uint8_t *rec, uint8_t slot, bool recovery, gk3_disp_plan *out);
/* 这类BCB在recovery为true时会交给recovery（调用方据此决定要不要先看boot镜像的ramdisk）。 */
bool gk3_bcb_for_recovery(gk3_bcb_kind k);
const char *gk3_disp_name(gk3_disp_action a);

/* 事件环：追加（覆盖最旧的），返回分到的 seq。 */
uint32_t gk3_rec_event_add(uint8_t *rec, gk3_ev_code code, uint8_t slot, uint32_t aux);
/* 按从旧到新取第 i 条（i < n）；返回环里有效的事件条数。 */
uint32_t gk3_rec_events(const uint8_t *rec, gk3_event *out, uint32_t max);
/* 把 seq ≤ upto 的事件都置"已通知"。 */
void gk3_rec_events_mark_notified(uint8_t *rec, uint32_t upto_seq);
const char *gk3_ev_name(gk3_ev_code c);

/* ------------------------------------------------------------------ 第二级版本块（两级加载，core/src/s2.c）
 *
 * ESP 上：EFI/gk3boot/gk3boot.efi 是第一级（固定路径，基本不改），EFI/gk3boot/<版本>/gk3boot.efi 是第二级
 * （版本目录里另有执行端 fastboot.img）。第一级按 GK3 记录里的版本块选版本目录、维护试启动次数。
 *
 * 版本块在 GK3 记录（记录版本仍是 1）的 384–528，小端：
 *   384  s2_magic u32 = 0x56334B47（字节 47 4B 33 56，"GK3V"）；不等于它时整块视为空
 *   388  s2_layout u8 = 1：读者只要求 ≥1；以后扩展只在本块末尾之后加字段；写者在块已存在时保留原值
 *   389  trial_state u8：0 无试启动，1 试启动中，2 已失败（失败的 trial_ver 留到第一级采纳下一份登记时覆盖）；其他值按 0
 *   390  trial_left u8：剩余试启动次数 0–7（读到更大的值按 7）
 *   391  trial_slot u8：登记时的目标槽 0=_a 1=_b，0xFF=不限（读到其他值按 0xFF）；没有试启动时写 0xFF
 *   392  req_id u64：最近一次被第一级采纳的登记文件的 id；0 = 没有
 *   400  trial_ver[64]：试启动版本串，ASCII，NUL 结尾并以 NUL 补齐；空串 = 无
 *   464  cur_ver[64]：当前版本串（已在一次 Android 开机完成中证明可用），编码同上
 *   528  last_slot u8：第二级最近一次启动 Android 所用的槽，0 未知 1=_a 2=_b（读到其他值按 0）
 * 字段里的版本串不合 gk3_s2_ver_ok 时按空串处理。比较版本串一律不分大小写：版本目录在 FAT 上，
 * 只差大小写的两个名字是同一个目录。 */
#define GK3_REC_S2_OFF   384u
#define GK3_REC_S2_END   529u    /* 本版认识的字段到 528 为止（含） */
#define GK3_S2_MAGIC     0x56334B47u
#define GK3_S2_LAYOUT    1u
#define GK3_S2_VER_MAX   63u     /* 版本串最长 63 个字符 */
#define GK3_S2_TRIES     3u      /* postinstall 登记的次数 */
#define GK3_S2_TRIES_MAX 7u
#define GK3_S2_SLOT_ANY  0xFFu   /* trial_slot：不限 */

typedef enum { GK3_S2T_NONE = 0, GK3_S2T_PENDING = 1, GK3_S2T_FAILED = 2 } gk3_s2t;

typedef struct {
    bool present;              /* s2_magic 对、s2_layout ≥ 1 */
    gk3_s2t trial_state;
    uint8_t trial_left;
    uint8_t trial_slot;        /* 0 / 1；0xFF = 不限 */
    uint64_t req_id;
    char trial_ver[64];
    char cur_ver[64];
    uint8_t last_slot;         /* 0 未知 1=_a 2=_b */
} gk3_s2rec;

/* 读版本块。块为空时 out 全零、present=false。 */
void gk3_rec_s2_get(const uint8_t *rec, gk3_s2rec *out);
/* 写版本块：块为空时写 magic 与 layout=1；块已在且 layout ≥ 1 时保留原 layout。只写本版认识的字段（384–528），
 * 本块末尾之后的字节不动；不合规的版本串写成空串；不封签（调用方 gk3_rec_seal）。in->present 不看。 */
void gk3_rec_s2_put(uint8_t *rec, const gk3_s2rec *in);
/* 版本串（= 版本目录名）：1–63 个字符，只含 [A-Za-z0-9._+-]，不等于 "." ".."，不等于（不分大小写）
 * EFI/gk3boot/ 下的保留名 gk3boot.efi、current、trial、log、probe，也不以 ".new" 结尾（写文件时的临时名）。 */
bool gk3_s2_ver_ok(const char *v);
/* 版本串排序（目录扫描按它降序）：数字段按数值比，其余按字节；只有逐字节相同的两个串才返回 0。 */
int gk3_s2_ver_cmp(const char *a, const char *b);
/* 两个版本串是否指同一个版本目录（不分大小写；NULL 与空串不等于任何串）。 */
bool gk3_s2_ver_eq(const char *a, const char *b);

/* 试启动失败的原因（事件 GK3_EV_S2_TRIAL_FAILED 的 aux） */
#define GK3_S2F_EXHAUSTED    1u  /* 次数用完 */
#define GK3_S2F_LOAD         2u  /* 第一级加载第二级失败 */
#define GK3_S2F_RETURNED     3u  /* 第二级返回 */
#define GK3_S2F_FAILOPEN     4u  /* 第二级 fail-open */
#define GK3_S2F_MISSING      5u  /* 版本目录缺失（没有非空的 gk3boot.efi） */
#define GK3_S2F_VOIDED       6u  /* HAL 判定这次没有按登记启动（作废） */
#define GK3_S2F_BOOT_CORRUPT 7u  /* 试启动版本发现选中槽的 boot_x 内容损坏 */

/* 登记文件 EFI/gk3boot/trial（postinstall 写，第一级读）：ASCII、LF、不超过 256 字节：
 *   GK3TRIAL 1
 *   version=<版本串>
 *   slot=<a|b>
 *   tries=<1-7>
 *   id=<16 位小写十六进制，不为全 0>
 * 第一行必须逐字节等于 "GK3TRIAL 1"；其后的键顺序不限，不认识的键忽略；四个键缺一、重复或值不合规则整份无效。 */
#define GK3_S2REQ_MAX 256u
typedef struct {
    char ver[64];
    uint8_t slot;              /* 0 = _a，1 = _b */
    uint8_t tries;             /* 1–7 */
    uint64_t id;
} gk3_s2req;
gk3_err gk3_s2req_parse(const uint8_t *buf, size_t len, gk3_s2req *out);
/* 测试用；postinstall 用 shell 写同样的字节。返回长度（不含 NUL）；参数不合规或放不下返回 -1。 */
long gk3_s2req_format(const gk3_s2req *r, char *out, size_t cap);

/* gk3.s1why 的各项（第一级交给第二级的 LoadOptions）：位序就是列举顺序，格式化时也按这个顺序列出。 */
#define GK3_S1W_TRIAL_MISSING   0x001u
#define GK3_S1W_TRIAL_EXHAUSTED 0x002u
#define GK3_S1W_TRIAL_NOWRITE   0x004u
#define GK3_S1W_TRIAL_LOAD      0x008u
#define GK3_S1W_TRIAL_RETURNED  0x010u
#define GK3_S1W_NO_CUR          0x020u
#define GK3_S1W_CUR_LOAD        0x040u
#define GK3_S1W_CUR_RETURNED    0x080u
#define GK3_S1W_POINTER         0x100u
#define GK3_S1W_SCAN            0x200u
#define GK3_S1W_COUNT           10u
/* 事件 GK3_EV_S2_FALLBACK 的 aux：bit0 no_cur、bit1 cur_load、bit2 cur_returned、bit3 pointer、bit4 scan；
 * 0 = 这几项都没有（第二级只在不为 0 时追加这条事件） */
#define GK3_S1W_EV_AUX(why) ((uint32_t)(((why) >> 5) & 0x1fu))
/* 第 bit 项的名字（trial_missing … scan）；越界返回 NULL */
const char *gk3_s1why_name(unsigned bit);
/* why → "trial_returned,no_cur,pointer"（逗号分隔、按位序；why 为 0 时是空串）。返回长度；放不下返回 -1。 */
long gk3_s1why_format(uint16_t why, char *out, size_t cap);
/* 上面的逆运算，顺序不限。不认识的项跳过（以后的第一级可能新增原因）；空串、空项（含开头、结尾多一个逗号）、
 * 项里有 [a-z0-9_] 之外的字节时返回 GK3_EINVAL（*why 置 0）。 */
gk3_err gk3_s1why_parse(const char *s, uint16_t *why);

/* 第一级的 ABI（交给第二级的 LoadOptions 键，见 gk3_s1_loadopts）。第一级接口冻结：以后的第一级必须能加载旧第二级，
 * 旧第一级也必须能加载新第二级（第二级缺 gk3.s1* 键时按"不经第一级"处理）。 */
#define GK3_S1_ABI 1u

/* 第一级的决定（纯函数）：调用方给出记录、登记文件的解析结果与"某版本目录里有没有非空的 gk3boot.efi"的回调。
 *   rec_ok：记录有效（gk3_rec_validate == GK3_OK，且读 misc 成功）；
 *   rec_wr：记录可写 —— 能读 misc，且记录不是 magic 对、版本号不同的那种（以后的格式：不重建、不写、不读版本块）；
 *   req：有效的登记文件，没有为 NULL。
 * 有登记文件、记录可写、且（记录无效或其 req_id 不等于登记的 id）时采纳：记录无效就先 gk3_rec_init；登记的版本等于
 * cur_ver 时只记 id、清空试启动字段，否则登记为试启动（trial_left = min(tries, 7)，覆盖原有的失败记录）。
 * 然后（记录有效或刚重建时）：试启动中的版本目录缺失 → 标失败（aux 5）；次数用完 → 标失败（aux 1）；否则次数减 1、
 * 作为首选候选。cur_ver 非空且不等于试启动候选时追加为候选，为空时 why 加 no_cur。
 * 记录有改动时 rec_write = true：调用方封签、写回 misc 并读回之后才能加载；写回失败时调 gk3_s1_plan_nowrite。 */
#define GK3_S1C_TRIAL   1u
#define GK3_S1C_CUR     2u
#define GK3_S1C_POINTER 3u
#define GK3_S1C_SCAN    4u
typedef struct {
    char ver[64];
    uint8_t kind;              /* GK3_S1C_* */
} gk3_s1cand;
typedef struct {
    bool rec_write;            /* 加载之前要先把 rec 写回 misc（写后读回） */
    unsigned n;
    gk3_s1cand c[2];           /* 首选候选（试启动、当前）；指针与扫描由调用方在这些都失败后再取 */
    uint16_t why;              /* GK3_S1W_* 的位掩码；调用方在后续失败时继续置位 */
} gk3_s1plan;
void gk3_s1_decide(uint8_t *rec, bool rec_ok, bool rec_wr, const gk3_s2req *req,
                   bool (*dir_ok)(void *ctx, const char *ver), void *ctx, gk3_s1plan *out);
/* 写回失败：这次不试启动（没有扣到次数就不能试）—— 从候选里去掉试启动版本并在 why 里加 trial_nowrite。
 * 返回 true = 去掉了一个试启动候选。 */
bool gk3_s1_plan_nowrite(gk3_s1plan *p);
/* 把进行中的试启动标成失败（trial_state=2、trial_left=0，trial_ver 保留）并追加事件 GK3_EV_S2_TRIAL_FAILED
 * （slot = trial_slot，aux = reason）。版本块不在或没有进行中的试启动时什么都不改、返回 false；true = 要写回。
 * rec 必须是有效记录；不封签。第一级（aux 1、2、3、5）与第二级（aux 4、7）共用。 */
bool gk3_s1_trial_failed(uint8_t *rec, uint32_t reason);
/* 目录扫描是否跳过 ver：rec 为盘上的记录 —— 本次决定之后写回成功时是内存中的那份，写回失败时是读到的那份
 * （gk3_s1_decide 改动之前的副本：采纳登记会覆盖 trial_ver，没写进去的那份里已看不到盘上失败的版本）；
 * rec_ok = 它有效（原本有效，或采纳时重建过）；req 可为 NULL。
 * 跳过：记录里 trial_state 为 1 或 2 时的 trial_ver；登记文件有效、而记录无效或其 req_id 不等于登记的 id 时
 * （登记没有被采纳），登记里的版本。 */
bool gk3_s1_scan_skip(const uint8_t *rec, bool rec_ok, const gk3_s2req *req, const char *ver);

/* 第一级交给第二级的 LoadOptions：外层的 LoadOptions（UCS-2，最多 in_chars 个字符，遇 NUL 停；in 可为 NULL）
 * 去掉以 gk3.s1= gk3.s1abi= gk3.ver= gk3.trial= gk3.s1why= 开头的词（空格或制表符分隔），其余的词按原顺序、
 * 以一个空格相连，再追加 "gk3.s1=<s1ver> gk3.s1abi=1 gk3.ver=<ver> gk3.trial=<0|1>"，why 不为 0 时再加
 * " gk3.s1why=<gk3_s1why_format>"。s1ver、ver 必须合 gk3_s2_ver_ok。返回字符数（不含结尾 NUL，out 总是
 * NUL 结尾）；参数不合规或放不下返回 -1。 */
long gk3_s1_loadopts(const uint16_t *in, size_t in_chars, const char *s1ver, const char *ver, bool trial,
                     uint16_t why, uint16_t *out, size_t out_chars);

/* ------------------------------------------------------------------ 开机菜单的触发（core/src/keys.c） */

/* 三个键（第二级 efi/lib/gk3keys.c 读 PMIC 电平时也用这几个位） */
#define GK3_KEY_POWER 0x1u
#define GK3_KEY_UP    0x2u
#define GK3_KEY_DOWN  0x4u
#define GK3_KEYS_POLL_MS 10u     /* 只按着电源键时，每隔这么久读一次 */
#define GK3_KEYS_WAIT_MS 2000u   /* 只按着电源键时最多等这么久 */

typedef struct {
    unsigned (*read)(void *ctx, unsigned which);   /* 只读 which 里的键，返回其中按下的（GK3_KEY_*）；出错按"没按" */
    uint64_t (*now_ms)(void *ctx);                  /* 单调的毫秒数 */
    void (*sleep_ms)(void *ctx, unsigned ms);
    void *ctx;
} gk3_keys_io;

typedef struct {
    bool menu;                 /* 显示菜单 */
    bool power, up, down;      /* power：第一次读到的电源键；up / down：最后一次读到的音量键 */
    uint32_t waited_ms;        /* 只按着电源键时等了多久 */
} gk3_keys_out;

/* 开机时要不要显示菜单：电源键没按着就不显示（只读一次电源键，不等待）；电源键与音量键都按着就显示；只按着电源键时
 * 每 GK3_KEYS_POLL_MS 读一次、最多 GK3_KEYS_WAIT_MS：音量键按下 → 显示，电源键松开或到时 → 不显示。返回 out->menu。 */
bool gk3_keys_menu(const gk3_keys_io *io, gk3_keys_out *out);

/* ------------------------------------------------------------------ boot.img v0–v2 */

#define GK3_BOOT_MAGIC "ANDROID!"
#define GK3_BOOT_ARGS_SIZE 512u
#define GK3_BOOT_EXTRA_ARGS_SIZE 1024u
#define GK3_BOOT_HDR_V1_SIZE 1648u
#define GK3_BOOT_HDR_V2_SIZE 1660u

typedef struct {
    uint32_t version, page_size;
    uint32_t kernel_size, ramdisk_size, second_size, recovery_dtbo_size, dtb_size;
    uint64_t kernel_off, ramdisk_off, second_off, recovery_dtbo_off, dtb_off;
    uint64_t total_size;            /* 各段按页对齐后的总长 */
    uint32_t os_version;
    char name[17];
    uint8_t id[32];                 /* 头里的 id；前 20 字节是 SHA-1 */
    const uint8_t *hdr;             /* 指回调用方的头缓冲区（cmdline 从这里取） */
} gk3_bootimg;

/* hdr 至少 1660 字节（v2；v0/v1 至少 1648/1632）。part_size：所在分区的字节数（0 = 不查）。
 * 校验 magic、版本 0–2、page_size ∈ {2048,4096,8192,16384}、v1+ 的 header_size、各段不越界不溢出。 */
gk3_err gk3_bootimg_parse(const uint8_t *hdr, size_t hdr_len, uint64_t part_size, gk3_bootimg *out);
/* 按 mkbootimg 复算 id：SHA1(kernel‖le32 len, ramdisk‖len, second‖len[, recovery_dtbo‖len][, dtb‖len])。
 * img 是整个镜像（≥ total_size）。不一致返回 GK3_EVERIFY。 */
gk3_err gk3_bootimg_verify_id(const gk3_bootimg *b, const uint8_t *img, size_t img_len, uint8_t got[20]);

/* ------------------------------------------------------------------ cmdline（README §5.4） */

/* 头里的 cmdline（512，NUL 结尾）直接接 extra_cmdline（1024）—— mkbootimg 把超过 511 字符的部分
 * 原样切到 extra，所以中间不加空格。返回长度；out 不够返回 -1。 */
long gk3_bootimg_cmdline(const gk3_bootimg *b, char *out, size_t out_len);

typedef struct {
    unsigned slot;              /* 0/1 → androidboot.slot_suffix=_a/_b（必需） */
    const char *bootloader;     /* "gk3boot-<ver>"，NULL 不加 */
    const char *event;          /* androidboot.gk3boot.event，NULL 不加 */
    const char *s1;             /* androidboot.gk3boot.s1=<第一级的版本>（LoadOptions 的 gk3.s1）：只在经第一级启动时给，NULL 不加 */
    const char *dir;            /* androidboot.gk3boot.dir=<加载的版本目录>（gk3.ver）：同上 */
    bool trial;                 /* androidboot.gk3boot.trial=1：这次加载的是试启动版本（gk3.trial=1），false 不加 */
    const char *s1why;          /* androidboot.gk3boot.s1why=<gk3.s1why>：第一级不是按记录直接加载时给，NULL 不加 */
    const char *mode;           /* androidboot.gk3boot.mode=observe|action（观察模式要能从 Android 侧认出来），NULL 不加 */
    const char *streak;         /* androidboot.gk3boot.streak=<GK3 连续未完成启动计数>（动作模式），NULL 不加 */
    const char *dispatch;       /* androidboot.gk3boot.dispatch=1：动作模式且 BCB 分派开着（HAL 据此决定 Parts 的
                                 * "重启到引导菜单"有没有用 —— 分派关时 reboot,bootloader 写的 BCB 只记录不执行）；NULL 不加 */
    const char *serialno;       /* androidboot.serialno（gk3_smbios_serial取到的整机序列号；init据此设ro.boot.serialno
                                 * 与ro.serialno，recovery里也一样）；NULL不加，由Android侧的serialno.rc决定 */
    bool force_normal_boot;     /* androidboot.force_normal_boot=1：boot镜像带recovery时的正常启动（first stage init
                                 * 见到它才切进first_stage_ramdisk/，否则进recovery）。base里的同名键总是去掉 */
    bool quiet_screen;          /* 正常启动Android时屏幕上不出现文字，留着gk3boot画的开机Logo（README §5.10）：
                                 * drm_client_lib.active=（值留空）：内核不建任何DRM客户端，没有fbdev与fbcon，msm沿用固件
                                 * 画面直到SurfaceFlinger第一次用显示；quiet：EFI stub不在固件控制台上打字（它只认这个开关），
                                 * 内核控制台只打警告以上（dmesg照样完整）。base里已有的键照base的，不再追加 */
} gk3_android_args;

/* Android 交接用：base 里已有的同名键先删掉（避免重复；不再传的 androidboot.gk3boot.entry 也删），再按结构体里的
 * 顺序追加。值里只允许 [A-Za-z0-9._+-:,=/]，否则 GK3_EINVAL（不给 cmdline 注入空格或引号的机会）。 */
gk3_err gk3_cmdline_android(const char *base, const gk3_android_args *a, char *out, size_t out_len);

typedef struct {
    const char *why;            /* gk3.why */
    unsigned slot;              /* gk3.slot */
    const char *bootver;        /* gk3.bootver */
    const char *disk;           /* gk3.disk = misc 的 PARTUUID */
    const char *esp;            /* gk3.esp = 入口自己所在 ESP 的 PARTUUID，NULL 不加 */
    bool dispatch;              /* gk3.dispatch=1：入口开着 BCB 分派（执行端据此决定重启类命令写不写 BCB） */
    bool fbtcp;                 /* gk3.fbtcp=1：执行端打开 TCP 5554（只来自条目 options，开发用；不认证） */
    const char *serialno;       /* gk3.serialno：执行端的USB序列号与getvar serialno（与Android的adb序列号相同）；
                                 * NULL不加，执行端用缺省值gaokun3 */
} gk3_fastboot_args;

/* 执行端用：去掉 androidboot.*、init=、firmware_class.path=（同 LiveCD 启动项
 * 的过滤，installer/tools/build/build-iso.sh 的 live_cmdline）、deferred_probe_timeout=、panic=、gk3.*，再追加
 * panic=10 gk3.mode=fastboot gk3.why= gk3.slot= gk3.bootver= gk3.disk= [gk3.esp=] [gk3.dispatch=1] [gk3.fbtcp=1]
 * [gk3.serialno=]。 */
gk3_err gk3_cmdline_fastboot(const char *base, const gk3_fastboot_args *a, char *out, size_t out_len);

/* ------------------------------------------------------------------ 整机序列号 */

/* 从SMBIOS结构表（入口点指向的那张表，不含入口点本身）取整机序列号，规则与
 * device/huawei/gaokun3/bin/gaokun3-serialno.sh相同：先Type 1（product_serial），再Type 3（chassis_serial）；
 * 截到第一个换行、去掉首尾空白后，空、None、Default…、To be filled…、含[A-Za-z0-9._-]以外字符的跳过。
 * 取到时写入out（NUL结尾），*type（可为NULL）给出来源的结构类型；都不可用返回GK3_ENOENT；
 * 先取到的那一项可用但比out长时返回GK3_ENOSPC，不退到下一项。这两种情况调用者都不传序列号，
 * 由脚本决定（脚本的第三个来源SoC序列号在UEFI里没有）。 */
gk3_err gk3_smbios_serial(const uint8_t *table, size_t len, char *out, size_t out_len, unsigned *type);

/* ------------------------------------------------------------------ boot镜像的ramdisk */

/* 解压ramdisk用的工作区（64 KiB回溯窗口加Huffman表），由调用者提供，不需要整份解压的内存。 */
#define GK3_RD_WORK_SIZE (80u * 1024u)

typedef enum { GK3_RD_RAW = 0, GK3_RD_GZIP, GK3_RD_LZ4 } gk3_rd_comp;

/* 依次收到解压后的数据；返回false就停下（gk3_ramdisk_unpack照常返回GK3_OK）。 */
typedef bool (*gk3_rd_sink)(void *ctx, const uint8_t *p, size_t n);

/* 解压boot镜像的ramdisk段：gzip（可多个成员，校验每个成员的CRC32，不符返回GK3_EVERIFY）、lz4 legacy
 * （BOARD_RAMDISK_USE_LZ4，lz4 -l）、不压缩的newc cpio。其他格式返回GK3_EMAGIC，数据损坏返回GK3_EINVAL；
 * 出错之前已经交给sink的数据不收回。work至少GK3_RD_WORK_SIZE字节；comp可为NULL。 */
gk3_err gk3_ramdisk_unpack(const uint8_t *in, size_t len, void *work, gk3_rd_sink sink, void *ctx, gk3_rd_comp *comp);

/* gk3_ramdisk_scan找的两样（BOARD_USES_RECOVERY_AS_BOOT时boot镜像的ramdisk就是recovery的ramdisk）： */
#define GK3_RD_FIRST_STAGE 0x1u  /* first_stage_ramdisk/：正常启动要加androidboot.force_normal_boot=1，first stage init
                                  * 见到它才切进这个目录（system/core/init/first_stage_init.cpp），不加就按根目录启动 */
#define GK3_RD_RECOVERY    0x2u  /* system/bin/recovery：不加这个参数启动的就是recovery */

/* 看ramdisk里的文件名。want里的项都见到就停止解压（mkbootfs按名字排序，first_stage_ramdisk/在system/之前，
 * 只找它时解压几KB就够）；没有全见到就解到底，*found给出见到的项。不核对gzip的CRC32（调用者应已核对
 * 整份boot镜像，入口核对的是头里的SHA-1(id)）。want里的项都见到时返回GK3_OK，即使后面的数据有错；
 * 否则格式认不出返回GK3_EMAGIC，解压出错、不是newc cpio或条目不完整返回GK3_EINVAL —— 这时说明不了
 * "没有"，*found只是出错之前见到的。comp可为NULL（GK3_EMAGIC时不写）。 */
gk3_err gk3_ramdisk_scan(const uint8_t *in, size_t len, void *work, unsigned want, unsigned *found,
                         gk3_rd_comp *comp);

/* ------------------------------------------------------------------ 开机Logo（ACPI BGRT，README §5.10） */

/* 固件开机时画的Logo，按ACPI的Boot Graphics Resource Table。 */
typedef struct {
    const uint8_t *bmp;         /* BGRT指向的BMP文件 */
    uint32_t bmp_len;           /* BMP文件头里的文件大小（已核对：54…64 MiB） */
    uint32_t x, y;              /* 固件画它的位置（左上角，像素） */
    unsigned count;             /* XSDT列出的BGRT张数 */
    unsigned index;             /* 用的是其中第几张（1起）；没有合格的为0 */
} gk3_bgrt;

/* 经ACPI 2.0的RSDP（固件配置表里的那一项；NULL表示没有）找BGRT：RSDP、XSDT、BGRT都先核对签名、长度与校验和再用
 * 其中的字段。XSDT里的每一张BGRT都核对（版本1、类型0即BMP、没有旋转、图片以"BM"开头、文件大小合理），用最后一张
 * 合格的：MateBook E Go先列平台静态表里的一张（标着旋转），最后才是开机Logo驱动装的那一张。
 * 返回GK3_OK；RSDP或XSDT不可用返回GK3_ENOENT/GK3_EMAGIC/GK3_ECRC/GK3_ERANGE，没有BGRT返回GK3_ENOENT，
 * 都不合格时返回最后一张的原因（GK3_EVERSION版本、GK3_EINVAL类型或旋转、GK3_EMAGIC图片不是BMP、GK3_ECRC、
 * GK3_ERANGE）。*out的count在任何情况下都填。只读给出的内存，主机测试用自己拼的表。 */
gk3_err gk3_bgrt_find(const uint8_t *rsdp, gk3_bgrt *out);

/* BMP（BITMAPINFOHEADER及以后的信息头，不压缩，24或32位，自下而上或自上而下）的宽与高。宽高都在1…8192之内、
 * 像素数据整个落在len之内才返回GK3_OK；其他格式GK3_EINVAL，越界GK3_ERANGE，不是"BM"开头GK3_EMAGIC。 */
gk3_err gk3_bmp_size(const uint8_t *bmp, size_t len, uint32_t *w, uint32_t *h);

/* 解成w*h个像素、从上到下逐行：每个像素4字节，依次为蓝、绿、红、0，与EFI_GRAPHICS_OUTPUT_BLT_PIXEL相同。
 * px_count小于w*h时返回GK3_ENOSPC；其余检查同gk3_bmp_size。 */
gk3_err gk3_bmp_decode(const uint8_t *bmp, size_t len, uint8_t *px, size_t px_count);

/* EFI LoadOptions：ASCII → UCS-2（含结尾 NUL）。非 ASCII 返回 GK3_EINVAL。out_chars 含 NUL。 */
gk3_err gk3_ascii_to_ucs2(const char *s, uint16_t *out, size_t out_chars);

/* ESP 上的路径（BLS 条目里那种以 '/' 分隔、以根为起点的写法）→ UEFI 路径（'\\' 分隔、以一个 '\\' 开头）。
 * 开头的重复分隔符折叠成一个；结尾的分隔符、空路径、没有任何文件名的路径、非 ASCII 字符都算非法
 * （GK3_EINVAL）。放不下时返回 GK3_ENOSPC —— 调用方不能把截断后的路径当成原路径用。out_chars 含结尾 NUL。 */
gk3_err gk3_esp_path(const char *in, uint16_t *out, size_t out_chars);

/* ------------------------------------------------------------------ EC 的开机看门狗（core/src/ecwdt.c） */

/* 固件每次开机以 60 秒武装 EC 的 POST 看门狗（EC 命令 0x55；DXE 早期由 HwOpenWdtDxe 武装，加载启动程序之前由
 * QcomBds 停止后重新武装），从内部存储启动时只在 ExitBootServices 时停止；到期后平板先收到一次电源键事件（扫描码
 * 0x0102，菜单把它当作确认），随后关机、再开机（推断是 EC 按住了电源键，直到 PMIC 的长按关机）。第二级在等人处理的状态里停止它（efi/lib/gk3ecwdt.c）。 */
#define GK3_EC_ADDR       0x38u   /* EC 在 I2C 上的地址（QUP 实例 16，0xA9C000） */
#define GK3_EC_CMD_WDT    0x55u
#define GK3_EC_WDT_STOP   3u
#define GK3_EC_WDT_ARM    1u
#define GK3_EC_WDT_FRAME  6u      /* 请求帧长度 */
#define GK3_EC_WDT_RSP    4u      /* 回包长度：err len data PEC */
#define GK3_EC_TRIES      3u      /* 固件 HwEcLib：失败最多试 3 次 */
#define GK3_EC_RETRY_MS   20u     /* 两次尝试之间等 20 ms */

/* CRC-8（多项式 0x07），从 crc 接着算 */
uint8_t gk3_ec_crc8(uint8_t crc, const uint8_t *p, size_t n);
/* 0x55 的请求帧：02 55 03 op hi lo */
void gk3_ec_wdt_frame(uint8_t op, uint16_t sec, uint8_t out[GK3_EC_WDT_FRAME]);
/* 校验带长度字节的回包（err len data… PEC，回包数据长度 ≥ 1 的命令，如 0x55）：err 必须为 0（否则 GK3_EIO），
 * 数据长度不超过 max_data 且落在 rsp_len 之内（否则 GK3_ERANGE），PEC 对（否则 GK3_ECRC）；参数不对 GK3_EINVAL。
 * 没有回包数据的命令回的是 err PEC（没有长度字节），不归本函数管：max_data 为 0 返回 GK3_EINVAL。 */
gk3_err gk3_ec_check(const uint8_t *req, size_t req_len, const uint8_t *rsp, size_t rsp_len, uint8_t max_data);

typedef struct {
    /* 一次传输：写 req（req_len 字节），再读 rsp_len 字节到 rsp；返回 0 = 传输成功，*done = 实际传输的字节数（写 + 读）；
     * 非 0 = 传输失败（原因由调用方记在 ctx 里） */
    int (*xfer)(void *ctx, uint8_t *req, size_t req_len, uint8_t *rsp, size_t rsp_len, size_t *done);
    void (*sleep_ms)(void *ctx, unsigned ms);
    void *ctx;
} gk3_ec_io;

/* 发一条 0x55 命令（op、sec）并校验回包，照固件 HwEcLib：最多 GK3_EC_TRIES 次、间隔 GK3_EC_RETRY_MS，每次尝试前把
 * rsp 清零。传输失败或字节数不是帧长加回包长时为 GK3_EIO，回包不对同 gk3_ec_check；返回最后一次的结果。
 * tries 非 NULL 时写入实际尝试的次数。io 或 io->xfer 为 NULL 时 GK3_EINVAL。 */
gk3_err gk3_ec_wdt_send(const gk3_ec_io *io, uint8_t op, uint16_t sec, uint8_t rsp[GK3_EC_WDT_RSP], unsigned *tries);

#ifdef __cplusplus
}
#endif
#endif /* GK3CORE_H */
