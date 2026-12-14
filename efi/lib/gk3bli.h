/*
 * gk3bli —— Boot Loader Interface 变量（厂商 GUID 4a67b082-0a4c-41cf-b6c7-440b29bb8c4f，systemd-boot 与 Visor
 * 都按它写）的读写，以及"某个句柄上的某个文件"的设备路径（LoadImage 按路径加载用）。第一级与第二级共用。
 */
#ifndef GK3BLI_H
#define GK3BLI_H

#include "gk3efi.h"

/* LoaderFeatures 的位（systemd-v257 src/fundamental/efivars-fundamental.h 的 EFI_LOADER_FEATURE_*；Visor src/include/loader_iface.h 的 LOADER_FEATURE_*） */
#define GK3_BLI_FEAT_CONFIG_TIMEOUT          (1ull << 0)
#define GK3_BLI_FEAT_CONFIG_TIMEOUT_ONE_SHOT (1ull << 1)
#define GK3_BLI_FEAT_ENTRY_DEFAULT           (1ull << 2)
#define GK3_BLI_FEAT_ENTRY_ONESHOT           (1ull << 3)

/* 我们写的 BLI 变量一律 NV|BS|RT */
#define GK3_BLI_ATTR (EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS)

/* 写字符串变量：val 非 NULL = 写（属性 GK3_BLI_ATTR，UTF-16LE + 结尾 NUL，最长 95 个字符），之后读回核对数据与属性；
 * val 为 NULL = 删（本来就没有算成功），之后读一次确认已不在。核对不上返回 EFI_DEVICE_ERROR。 */
EFI_STATUS gk3_bli_set(const CHAR16 *name, const char *val);
/* 读字符串变量（UCS-2 → ASCII，非 ASCII 记成 '?'），out 总是 NUL 结尾。cap 最大 256：数据超过 2*(cap-1) 字节
 * 返回 EFI_BUFFER_TOO_SMALL（out 为空串）。不存在返回 EFI_NOT_FOUND。 */
EFI_STATUS gk3_bli_get(const CHAR16 *name, char *out, size_t cap);
/* LoaderFeatures（u64，小端 8 字节）。不存在、读不出或长度不是 8 时返回 false（*out 为 0）。 */
bool gk3_bli_features(uint64_t *out);

/* 设备路径 = dev 的设备路径（去掉结束节点）+ MEDIA_FILEPATH_DP(path) + 结束节点，gk3_alloc 分配（调用方 gk3_free）。
 * path 是以 '\' 开头的 UEFI 路径。dev 没有设备路径或分配失败返回 NULL。 */
EFI_DEVICE_PATH_PROTOCOL *gk3_file_dp(EFI_HANDLE dev, const CHAR16 *path);

#endif
