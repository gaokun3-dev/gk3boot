# `gk3boot`：两级启动入口与Fastboot执行端

本仓库实现gaokun3在UEFI固件（无Android ABL）下启动Android的程序：ESP上固定路径的第一级（构建产物`gk3boot-stage1.efi`，装为`EFI/gk3boot/gk3boot.efi`）、版本目录里的第二级`gk3boot.efi`、主机与设备侧的`misc`分区工具`gk3-misc`、用户态Fastboot与恢复出厂执行端`gk3-fastbootd`及其initramfs（`fastboot.img`），以及它们共用的盘上格式库`libgk3core`。

本仓库从[gaokun-android](https://github.com/gaokun3-dev/gaokun-android)的`tools/gk3boot/`与`scripts/gk3boot/`拆分而来，保留了提交历史。下文中`device/…`、`docs/…`等路径均指gaokun-android仓库中的文件，`installer/…`指安装器仓库[installer](https://github.com/gaokun3-dev/installer)。

相关系统与模块文档：

- [docs/dev/android-bringup.md](https://github.com/gaokun3-dev/gaokun-android/blob/dev/docs/dev/android-bringup.md)（A/B分区、OTA与SELinux整体架构）
- [device/huawei/gaokun3/prebuilt-gk3boot/README.md](https://github.com/gaokun3-dev/gaokun-android/blob/dev/device/huawei/gaokun3/prebuilt-gk3boot/README.md)（ROM侧预编译产物的放入方式）
- [installer](https://github.com/gaokun3-dev/installer)（安装器：初始化`misc`、写入ESP布局与外层启动管理器）

## 1. 架构与目录结构

### 1.1 启动链

华为MateBook E Go的UEFI固件只加载ESP上的PE/COFF程序，不读取Android的`misc`与`boot_a`/`boot_b`裸分区。启动链如下：

```text
UEFI固件
  → 外层启动管理器（Visor或systemd-boot，EFI/BOOT/BOOTAA64.EFI）
  → 条目 loader/entries/gk3-android.conf
  → 第一级 \EFI\gk3boot\gk3boot.efi：选出版本目录、维护试启动次数
  → 第二级 \EFI\gk3boot\<版本>\gk3boot.efi：A/B选槽、tries递减、BCB分派、启动菜单
  → Android，或boot_x里的recovery、执行端（boot_x的内核 + fastboot.img）、第三方Recovery
```

- 外层只负责列出并启动系统。Android与外层之间只经过两样标准接口：安装器写入一次的BLS条目（§2.2），以及Boot Loader Interface（BLI）的EFI变量（`LoaderEntrySelected`、`LoaderEntryOneShot`、`LoaderConfigTimeoutOneShot`、`LoaderFeatures`等）。
- 第一级的路径与接口固定，很少更新；第二级按版本目录部署，OTA与安装器写入新版本后先试启动，失败时第一级回到当前版本（§4.5）。
- 第二级用Linux EFI Stub直接从`boot_a`/`boot_b`分区加载内核（§5.4）。ESP上不再保存内核副本，启动Android只用到ESP上的第一级与第二级。

### 1.2 目录结构

```text
.
├── core/                  # libgk3core：纯C11、零堆分配、宿主/UEFI/Android共用的盘上格式与决策库
│   ├── include/gk3core.h  # 单一公共头文件（小端读写、CRC32/SHA-1、GPT/BCB/BCAB/VAB/GK3记录、Boot Image、cmdline、选槽、
│   │                      #   分派、第二级版本块与第一级的决定、开机菜单的按键判定）
│   ├── src/               # 实现文件（s2.c：版本块、登记文件、第一级的决定；keys.c：按键判定）
│   └── Android.bp         # ROM构建时本仓库检出至bootable/gk3boot，供boot_control HAL与gaokun3-bootimg-extract静态链接
├── misc/
│   └── gk3-misc.c         # 命令行工具：dump / select / gpt / bootimg / init（--slot、--s2ver）
├── efi/
│   ├── lib/               # gk3efi（控制台、日志、文件、变量）、gk3disk（找盘、GPT、misc读写）、gk3bli（BLI变量与文件设备路径）、
│   │                      #   gk3keys（PMIC按键电平），第一级与第二级共用
│   ├── stage1/            # 第一级（gk3boot-stage1.efi）
│   ├── boot/              # 第二级（gk3boot.efi）：选槽与分派、Linux EFI Stub交接（handoff.{c,h}）、启动菜单（menu.{c,h}、mkfont.py）
│   └── probe/             # gk3probe.efi：硬件探针（BlockIo、GPT、misc、boot_x、Watchdog与ResetSystem、按键与触摸）；除自己的
│                          #   日志外不写盘，但按选项会启动触摸、把gpio174拉低（gk3probe.touchstart）或给设备绑驱动
├── fastbootd/             # gk3-fastbootd：Fastboot协议守护进程与--wipe-data / --clear-bcb / --loader-menu / --clear-oneshot子命令
├── initramfs/             # fastboot.img的构建脚本、PID 1（/init）与辅助工具gk3-fbi
├── test/                  # 单元测试（libgk3core）、AOSP对照测试、gk3-misc测试、fastbootd测试与实机向量
├── qemu/                  # AAVMF + systemd-boot（或Visor）+ NVMe整盘的QEMU端到端测试（测试盘生成、判定脚本）
└── scripts/               # 构建镜像、容器与QEMU测试脚本、版本串（version.sh）、上游参考克隆（clone-refs.sh）
```

### 1.3 代码约束（`libgk3core`）

- 纯C11（`-std=c11`），只依赖`<stdint.h>`、`<stddef.h>`、`<stdbool.h>`，可在宿主（glibc/musl/macOS）、UEFI（`-ffreestanding -fno-builtin -mgeneral-regs-only`，EFI侧另有`-mstrict-align`）与Android vendor（`cc_library_static`）之间直接共用。
- 不分配动态内存（不调用`malloc`/`free`），缓冲区由调用方在栈或静态区提供。
- 盘上格式不直接映射C结构体，一律按显式的小端字节序读写（`core/include/gk3core.h`），并在`gk3rec.c`中用`_Static_assert`断言字段偏移与边界。
- 对外的纯函数只接收与输出字节缓冲区，不发起I/O；需要I/O的地方（例如第一级判断版本目录是否存在、开机菜单读按键）由调用方以回调提供。

## 2. ESP布局

### 2.1 本仓库程序使用的文件

| 路径 | 内容 | 写入者 |
|---|---|---|
| `loader/entries/gk3-android.conf` | 唯一的Android条目（§2.2） | 安装器；从旧布局迁移时由OTA postinstall写入一次 |
| `EFI/gk3boot/gk3boot.efi` | 第一级 | 安装器；迁移时由postinstall在它不存在时写入一次 |
| `EFI/gk3boot/current` | 指针文件（§3.6） | 安装器；HAL在它与记录里的当前版本不同时改写；迁移时由postinstall写入 |
| `EFI/gk3boot/trial` | 登记文件（§3.6），临时 | postinstall；HAL在试启动有结论后删除 |
| `EFI/gk3boot/<版本>/gk3boot.efi`、`fastboot.img` | 第二级、执行端 | 安装器（安装器锁定的版本）、postinstall（ROM自带的版本）；HAL回收不再需要的版本目录 |
| `EFI/gk3boot/log/boot-N.txt` | 第二级的ESP日志（§5.9） | 第二级 |
| `EFI/gk3recovery/ramdisk.img` | 第三方Recovery的ramdisk（§5.8） | 用户或第三方工具 |

- 外层本身（`EFI/BOOT/BOOTAA64.EFI`、Visor的`EFI/visor/`、systemd-boot的`loader/loader.conf`）由安装器管理。`EFI/Microsoft/**`、用户自己的条目、`EFI/Linux/*.efi`与其他发行版的目录不属于我们，任何组件都不改动。
- `EFI/gk3boot/`下的保留名：`gk3boot.efi`、`current`、`trial`、`log`、`probe`（gk3probe的目录），以及以`.new`结尾的名字（写文件时的临时名），均不分大小写。版本串不得等于其中任何一个（`gk3_s2_ver_ok`）；HAL回收版本目录时只删除名字通过`gk3_s2_ver_ok`、不在保留名里的子目录。
- 第三方Recovery不放在`EFI/gk3boot/`下：旧版HAL与旧版安装器会删除`EFI/gk3boot/`里没有条目引用的子目录。

### 2.2 启动条目

`loader/entries/gk3-android.conf`全文71字节（ASCII、LF、末尾有换行，sha256 `62802245c7d9d221fa8e105b3735c18ba2d5930ddaa9d87c87a1a6103c19646c`）：

```
title      Android
sort-key   0gk3
efi        /EFI/gk3boot/gk3boot.efi
```

- 不写`options`：第二级需要的一切由第一级与第二级自己决定。条目里给出的`options`由第一级原样转交第二级（§4.3），只用于调试与测试。
- 条目ID：systemd-boot下为`gk3-android.conf`，Visor下为`gk3-android`。第二级、执行端与HAL都不构造ID、也不拿它和写死的名字比较，需要时一律取外层写入的`LoaderEntrySelected`（例外：从0.3.0布局迁移后的第一次开机，HAL的迁移清理删掉了`LoaderEntrySelected`所指的旧条目时，在`LoaderEntries`里找`gk3-android.conf`或`gk3-android`，之后回到Android改用它，见设备树`boot_control/Bli.cpp`的`BliSelfRemovedIf`）；撤销预置的`LoaderEntryOneShot`之前只拿它与`LoaderEntrySelected`（第二级另与这次写下的值）比较（§5.7）。
- systemd-boot下，没有`LoaderEntryDefault`、`loader.conf`也没有能匹配的`default`行时，默认项是排在最前的条目；`0gk3`排在字母开头的`sort-key`之前，所以默认仍是Android。

### 2.3 从0.3.0布局迁移

0.3.0及以前的ESP上有两槽的入口条目`gk3boot-android-{a,b}.conf`（指向`EFI/gk3boot/<版本>/gk3boot.efi`）、直连条目`<machine-id>-android-{a,b}.conf`与内核副本`/<machine-id>/android/slot_{a,b}/`、`gk3prev-android-*.conf`、`gk3boot-tools.conf`，以及`loader.conf`里的`default *-android-<x>.conf`。

- OTA的postinstall写入第一级、`gk3-android.conf`、指向旧版本的指针文件与登记文件，并把两槽的旧入口条目改写成指向第一级（保留原有的`options`）。旧第二级因此仍可作为当前版本启动。
- 新第二级经第一级启动、HAL提交之后，HAL删除`loader.conf`里我们写的`default`行与旧布局的条目、内核副本与旧版本目录。
- 清理完成之前，执行端在`flash:boot_x`之后仍同步该槽直连条目的内核副本（§6.5）。

## 3. 盘上格式

### 3.1 `misc`分区64 KiB布局

| 字节范围 | 大小 | 结构 | 读写方 |
|---|---|---|---|
| `0..2047` | 2 KiB | `bootloader_message`（BCB） | Android `init`/`recovery`、第二级（动作模式分派）、`gk3-fastbootd` |
| `2048..4095` | 2 KiB | `bootloader_control`（BCAB，前32字节有效） | Android `boot_control` HAL、第二级（动作模式扣减`tries_remaining`、标记不可启动）、`gk3-fastbootd`（`set_active`） |
| `4096..8191` | 4 KiB | 保留 | 不触碰 |
| `8192..10239` | 2 KiB | `gk3_record` v1（GK3私有记录，§3.3） | 第一级（只写版本块）、第二级、`boot_control` HAL、`gk3-fastbootd`、`gk3-misc` |
| `10240..32767` | 22 KiB | 保留 | 不触碰 |
| `32768..65535` | 32 KiB | `MiscVirtualAbMessage`（`@32768`，64字节）等系统区 | Android `libsnapshot`、第二级（只读）、`gk3-fastbootd`（只读，`snapshot-update cancel`收尾时置`NONE`） |

### 3.2 `bootloader_control`（BCAB，`@2048`，32字节）

与AOSP `hardware/interfaces/boot/1.1/default/boot_control/include/private/boot_control_definition.h`逐字节一致：

| 偏移 | 大小 | 字段 | 说明 |
|---|---|---|---|
| `0..3` | 4 | `slot_suffix[4]` | 固定`"a\0\0\0"`或`"_a\0\0"`（实现只读槽数组，写回时保留原字段；初始化写`"_a\0\0"`） |
| `4..7` | 4 | `magic` | 小端`0x42414342`（`"BCAB"`） |
| `8` | 1 | `version` | `1` |
| `9..10` | 2 | 位域（`u16`） | `nb_slot[0:2]`（`=2`）、`recovery_tries_remaining[3:5]`、`merge_status[6:8]` |
| `11` | 1 | `reserved0[1]` | 保留 |
| `12..19` | 8 | `slot_info[4]` | 每槽`u16`（`_a`在`12..13`，`_b`在`14..15`，其余两槽在`16..19`）：`priority[0:3]`（0..15）、`tries_remaining[4:6]`（0..7）、`successful_boot[7]`、`verity_corrupted[8]`、`reserved[9:15]` |
| `20..27` | 8 | `reserved1[8]` | 保留 |
| `28..31` | 4 | `crc32_le` | 前28字节的IEEE 802.3 CRC32（`zlib::crc32(0, buf, 28)`） |

槽可启动的条件：`priority > 0 && (successful_boot != 0 || tries_remaining > 0)`。

### 3.3 `gk3_record` v1（`@8192`，2048字节）

| 字节范围 | 大小 | 字段 | 说明 |
|---|---|---|---|
| `0..3` | 4 | `magic` | 小端`0x52334B47`（`"GK3R"`） |
| `4..5` | 2 | `version` | 小端`1` |
| `6..7` | 2 | `size` | 小端`2048` |
| `8..11` | 4 | `flags` | bit0=`migrated`（已完成BCB首跑迁移），bit1=`in_fallback`（上一次为回落启动），bit2停用 |
| `12..15` | 4 | `dispatch_ver` | 完成首跑迁移时的分派规则版本（`GK3_DISPATCH_VER = 1`） |
| `16..19` | 4 | `seq` | 事件序号计数（`u32`小端） |
| `20` | 1 | `boot_streak` | 连续未收到Android开机完成确认的启动次数（第二级动作模式`+1`，HAL开机完成时清零） |
| `21..22` | 2 | 停用 | 原来的双系统一次性意图 |
| `23` | 1 | `dispatch_why` | 最近一次分派的BCB类型（`gk3_bcb_kind`） |
| `24` | 1 | `dispatch_slot` | 最近一次分派时的目标槽 |
| `25` | 1 | `dispatch_count` | 同一份BCB连续分派的次数（wipe上限3次，交给recovery上限3次） |
| `26` | 1 | `ev_head` | 事件环下一个写入位置 |
| `27` | 1 | `ok_streak` | 已标成功的槽连续未开机完成的次数（达到`GK3_BOOTLOOP_THRESHOLD = 5`时进执行端菜单） |
| `28..47` | 20 | `dispatch_digest[20]` | 分派时BCB前2 KiB的SHA-1摘要 |
| `48..67` | 20 | `migrated_digest[20]` | 首跑迁移时被清除的BCB的SHA-1摘要 |
| `68..99` | 32 | `migrated_command[32]` | 首跑迁移时被清除的BCB `command`原文 |
| `100..355` | 256 | `migrated_recovery[256]` | 首跑迁移时被清除的BCB `recovery`原文（截断） |
| `356..359` | 4 | `bcb_seen` | 分派关闭时最近一次记过`bcb_ignored`事件的BCB摘要标识（`u32`），只用来让同一份BCB只记一次事件、只写一次ESP日志 |
| `360..361` | 2 | 停用 | 原来的默认系统请求与缓存 |
| `362..383` | 22 | 保留 | 置零 |
| `384..528` | 145 | 第二级版本块 | §3.4 |
| `529..1023` | 495 | 保留 | 置零 |
| `1024..1535` | 512 | `events[32]` | 32条×16字节的事件环（每条：`seq u32` / `code u16` / `slot u8` / `flags u8`（bit0已通知） / `aux u32` / `reserved u32`），事件码见§3.5 |
| `1536..2043` | 508 | 保留 | 置零 |
| `2044..2047` | 4 | `crc32_le` | 前2044字节的CRC32 |

- 停用的字段（flags bit2、`21`、`22`、`360`、`361`，事件码10–13）位置保留、不挪作他用。第二级写记录之前用`gk3_rec_clear_retired`把它们清零，降级期间旧HAL写入的请求因此作废。
- 记录版本仍是1。扩展只在版本块里进行，由版本块自己的`s2_layout`区分；旧第二级与旧HAL整份读改写记录，版本块原样保留。
- `gk3_rec_validate`遇到版本号不同的记录判为无效（`GK3_EVERSION`）。第二级照旧重建无效记录；第一级遇到`GK3_EVERSION`时不重建、不写入、不读其中的版本块，以后升级记录版本时，很少更新的第一级也不会把新版记录改回v1。

### 3.4 第二级版本块（`@8192+384`）

| 偏移 | 大小 | 字段 | 编码与含义 | 写入者 |
|---|---|---|---|---|
| 384 | 4 | `s2_magic` | 小端`0x56334B47`（字节`47 4B 33 56`，`"GK3V"`）；不等于它时整块视为空 | 第一级、第二级、HAL、安装器 |
| 388 | 1 | `s2_layout` | `1`。读者只要求≥1；以后扩展只在本块末尾之后加字段，写者在块已存在时保留原值 | 同上 |
| 389 | 1 | `trial_state` | `0`无试启动，`1`试启动中，`2`已失败（失败的`trial_ver`一直留在记录里，直到第一级采纳下一份登记，其间目录扫描不选它）；其他值按0处理 | 第一级、第二级（试启动版本fail-open时标失败，aux 4；发现选中槽的`boot_x`内容损坏时标失败，aux 7）、HAL |
| 390 | 1 | `trial_left` | 剩余试启动次数，0–7 | 第一级（每次加载试启动版本之前减1）、HAL |
| 391 | 1 | `trial_slot` | 登记时的目标槽：0=`_a`，1=`_b`，`0xFF`=不限 | 第一级、HAL |
| 392 | 8 | `req_id` | 小端u64，最近一次被第一级采纳的登记文件的`id`；0=没有 | 第一级 |
| 400 | 64 | `trial_ver` | 试启动版本串，ASCII，NUL结尾并以NUL补齐；空串=无 | 第一级、HAL |
| 464 | 64 | `cur_ver` | 当前版本串，编码同上 | HAL（提交、接管）、安装器（初始化） |
| 528 | 1 | `last_slot` | 第二级最近一次启动Android所用的槽：0=未知，1=`_a`，2=`_b` | 第二级 |

版本串规则（`gk3_s2_ver_ok`）：1–63个字符，只含`[A-Za-z0-9._+-]`，不等于`.`、`..`与§2.1的保留名。字段里的串不合规时按空串处理。版本比较（`gk3_s2_ver_cmp`，目录扫描排序用）按数字段的数值、其余部分的字节比较。

`libgk3core`的接口：`gk3_rec_s2_get`/`gk3_rec_s2_put`（读写版本块，块为空时写入magic与layout，只写本版认识的字段、不封签）、`gk3_s2req_parse`（登记文件）、`gk3_s1_decide`（第一级的决定，纯函数）、`gk3_s1_trial_failed`（标失败并记事件）、`gk3_s1_scan_skip`（目录扫描的排除规则）、`gk3_s1_loadopts`（交给第二级的LoadOptions）。安装器用`gk3_misc_build_install(head, rec, slot, s2ver)`（与`gk3-misc init --slot a --s2ver <版本>`相同）一步初始化空BCB、槽`_a`（`15/6/未成功`）与带`migrated`标记、`cur_ver`的记录。

### 3.5 事件码

| 码 | 名字 | slot | aux |
|---|---|---|---|
| 1 | `fallback` | 回落到的槽 | 原来的active槽 |
| 2 | `boot_corrupt` | 损坏的槽 | 第二级发现的内容错误：1头部，2 SHA-1(id)，3内核不是PE，4没有ramdisk，5 FDT无效 |
| 3 | `bcb_dropped` | `0xFF` | `gk3_bcb_kind` |
| 4 | `wipe_failed` | `0xFF` | 分派次数 |
| 5 | `refused_merging` | 槽 | VAB状态 |
| 6 | `bootloop` | 槽 | `ok_streak` |
| 7 | `noslot` | `0xFF` | 当时的active槽 |
| 8 | `migrated` | `0xFF` | `dispatch_ver` |
| 9 | `bcb_ignored` | `0xFF` | `gk3_bcb_kind` |
| 10–13 | `default_reset`、`intent_dropped`、`to_windows`、`default_set` | | 停用：不再产生，名字保留，便于查看旧事件 |
| 14 | `recovery_loop` | 槽 | `gk3_bcb_kind` |
| 15 | `s2_trial_failed` | `trial_slot` | 原因：1次数用完，2加载失败，3第二级返回，4第二级fail-open，5版本目录缺失，6 HAL判定这次没有按登记启动（作废），7试启动版本发现选中槽的`boot_x`内容损坏 |
| 16 | `s2_fallback` | `0xFF` | 位掩码，来自`gk3.s1why`：bit0 `no_cur`，bit1 `cur_load`，bit2 `cur_returned`，bit3 `pointer`，bit4 `scan` |

`s2_trial_failed`由写`trial_state=2`的一方追加；`s2_fallback`由第二级在动作模式下、`gk3.s1why`含上述任一项时追加（第一级只为试启动写记录）。

### 3.6 登记文件与指针文件

登记文件`EFI/gk3boot/trial`：ASCII、LF、不超过256字节，postinstall先写`trial.new`再改名。

```
GK3TRIAL 1
version=<版本串>
slot=<a|b>
tries=<1-7>
id=<16位小写十六进制，不为全0>
```

第一行必须逐字节等于`GK3TRIAL 1`；其后的键顺序不限，不认识的键忽略；四个键缺一或值不合规则整份无效。`id`只用来区分"这一份登记有没有被采纳过"。

指针文件`EFI/gk3boot/current`：一行版本串加LF（不超过64字节），先写`current.new`再改名。它是记录缺少当前版本时的已知可用版本：从旧布局迁移时写成旧入口条目所指的版本，试启动失败或写`misc`失败时第一级先回到这个版本，而不是目录扫描。

## 4. 第一级（`gk3boot-stage1.efi`）

### 4.1 职责与禁止事项

第一级只做三件事：选出一个第二级版本目录、维护试启动次数、用`LoadImage`/`StartImage`把控制交给第二级。

- 不显示菜单、不画图、不读按键；ConOut只在终止路径（§4.4）输出ASCII文字。
- 不写ESP。写入只限两处：GK3记录的版本块（采纳登记、扣减次数、标失败），以及终止路径里的`LoaderConfigTimeoutOneShot`；不碰BCB、BCAB与其他变量。
- 任何情况下都不返回外层：第二级加载失败或返回时换下一个候选，全部失败时走终止路径。
- 正常开机的I/O：GPT与2 KiB记录各读一次、登记文件`Open`一次（不存在）、加载第二级。PE不超过64 KiB（`efi/Makefile`的`check`断言），二进制里有ASCII标记`gk3boot-stage1 <版本>`，postinstall据此校验。

### 4.2 选择版本目录

规则在`core/src/s2.c`（`gk3_s1_decide`，主机单测）：

1. 找盘、读GPT、定位`misc`、读记录。记录所在的2 KiB读取失败时整次不写`misc`；记录版本号不同（`GK3_EVERSION`）时同样不写、不读版本块。
2. ESP上有有效的登记文件、而记录还没有采纳过它（`req_id`不同，或记录无效）时采纳它：记录无效就先重建；登记版本等于`cur_ver`时只记`id`、清空试启动字段；否则`trial_state=1`、`trial_ver`/`trial_slot`/`trial_left`取自登记（覆盖原有的失败记录）。
3. 试启动中：版本目录缺失（`gk3boot.efi`不存在或为空）或次数用完时标失败；否则次数减1，试启动版本成为首选候选。
4. `cur_ver`非空时追加为候选。
5. 要写记录时先封签、写回并读回比对；写不进去就从候选里去掉试启动版本（没扣到次数就不能试）。
6. 依次加载候选；都失败后再依次取指针文件里的版本、目录扫描（`EFI/gk3boot/`下名字合规、有`gk3boot.efi`的子目录，按`gk3_s2_ver_cmp`降序）。扫描跳过记录里进行中与失败的`trial_ver`，以及没有被采纳的登记里的版本，所以没扣次数的试启动版本与失败的版本都不会经扫描加载。第5步写不进去时按读到的那份记录判断：内存里的那份没有写进`misc`，采纳登记时它的`trial_ver`已被登记的版本覆盖。

加载之前把看门狗设为120秒（代码`0x10003`），第二级早期卡死时由固件复位。试启动版本加载失败或返回时，同一次开机内标失败、改加载下一个候选。

### 4.3 交给第二级的LoadOptions（第一级ABI 1）

第一级把外层传来的LoadOptions去掉以`gk3.s1=`、`gk3.s1abi=`、`gk3.ver=`、`gk3.trial=`、`gk3.s1why=`开头的词，其余原样转交，再追加：

| 键 | 值 | 第二级的用法 |
|---|---|---|
| `gk3.s1` | 第一级的版本串 | 存在即"经第一级启动"；传给Android `androidboot.gk3boot.s1` |
| `gk3.s1abi` | `1` | 以后扩展接口时据此判断 |
| `gk3.ver` | 加载的版本目录名 | 与编译进来的版本不同时记一条日志、照常运行；传给Android `androidboot.gk3boot.dir` |
| `gk3.trial` | `0` / `1` | `1`=这次是试启动版本（§4.5） |
| `gk3.s1why` | 只在这次不是按记录直接加载时出现。逗号分隔，按固定顺序（`gk3_s1why_format`的位序，与发生先后无关）：`trial_missing`、`trial_exhausted`、`trial_nowrite`、`trial_load`、`trial_returned`、`no_cur`、`cur_load`、`cur_returned`、`pointer`、`scan` | 记`s2_fallback`事件（§3.5）；原样传给Android `androidboot.gk3boot.s1why`。不认识的项跳过、其余照用（以后的第一级可以新增原因）；空串、有空项或有`[a-z0-9_]`之外的字节时整个忽略（原文要原样进cmdline） |

这是冻结的接口：以后的第一级必须能加载旧第二级，旧第一级也必须能加载新第二级。第二级没有收到`gk3.s1`时按"不经第一级"处理，其余几个键一并不认。

### 4.4 终止路径

没有任何第二级可用时，第一级在ConOut上输出`gk3boot: no usable boot program under \EFI\gk3boot\`与每个候选的原因；一个版本都没有试过时另起一行`nothing to try: <N> version directories found, none usable; GK3 record <valid|invalid|unreadable>[; <gk3.s1why的各项>]`，说明是没有可用的版本目录（没有，或都按记录与登记排除了），而不是加载失败。第一级不写ESP日志，屏幕是唯一的诊断。然后：

- 外层的`LoaderFeatures`有bit1（`CONFIG_TIMEOUT_ONE_SHOT`）时写`LoaderConfigTimeoutOneShot=menu-force`（属性`NV|BS|RT`，读回核对），10秒后冷复位：外层显示菜单、不倒计时，用户可以进入其他系统或安装器。
- 否则（没有bit1，或写入、读回失败）关闭看门狗，60秒后关机。变量没有写好时不复位：复位后外层会按默认项再次启动第一级。

两种结局本身都不复位进入循环，但第一级不停止固件的EC开机看门狗（§5.5）：没人操作时它约60秒后先到，平板关机再开机。外层不倒计时的菜单把它送来的电源键当作确认、启动默认项，60秒后关机的一支也被它抢先；外层的默认项仍是第一级时，平板因此每约一分钟重启一次，直到有人操作。这一情形只在没有任何可用的第二级时出现。

### 4.5 试启动与提交

```text
           postinstall写登记文件（新id）
                 │
                 ▼ 第一级采纳
 NONE ───────────────────────► PENDING(ver, slot, left) ◄──────────────┐
  ▲   ▲                            │  第一级每次加载之前left-1           │
  │   │                            │  次数用完、目录缺失、加载失败、       │ 第一级采纳下一份登记
  │   │                            │  返回、第二级fail-open、HAL作废       │ （版本不等于cur_ver）
  │   │                            ▼                                     │
  │   │                         FAILED(ver) ─────────────────────────────┘
  │   │                            │  ver留在记录里，目录扫描不选它
  │   └────────────────────────────┘  第一级采纳下一份登记（版本等于cur_ver）
  │
  └── HAL提交：cur_ver = ver
```

- 第二级在`gk3.trial=1`时：fail-open先把试启动标成失败（事件15，aux 4）；选中槽的`boot_x`内容损坏时不写BCAB，标失败（aux 7）、预置`LoaderEntryOneShot`后冷复位，交给当前版本判断（§5.3）。
- 提交由`boot_control` HAL在开机完成时决定：版本块处于试启动中、这次经第一级启动、`androidboot.gk3boot.trial=1`、`dir`等于`trial_ver`且槽相符时提交（`cur_ver=dir`、清空试启动字段），版本或槽不符时作废。提交后HAL改写指针文件、删除登记文件、回收其余版本目录，失败的版本仍留在记录里。
- 与A/B槽的试启动叠加：OTA给新槽`tries 6`，postinstall登记`tries=3`。新第二级正常而新ROM无法启动时，三次之后第一级改回当前版本，再由第二级扣完新槽的次数回落到旧槽；新第二级立即失败时，同一次开机改加载当前版本。试启动期间进入recovery或执行端同样消耗试启动次数。

## 5. 第二级（`gk3boot.efi`）

### 5.1 选项（LoadOptions）

以空格分隔的键值，未识别的键忽略；值不合法时fail-open（§5.6）。经第一级启动时，条目的`options`由第一级原样转交。

| 选项 | 取值 | 说明 |
|---|---|---|
| `gk3.s1`、`gk3.s1abi`、`gk3.ver`、`gk3.trial`、`gk3.s1why` | 见§4.3 | 第一级交来的键。值不合规时记日志、按缺省处理，不fail-open |
| `gk3.observe` | `0` / `1` | `1`=观察模式：决策照算，"会怎么做"只记日志；不写`misc`、不扣`tries`、不消费BCB，每次开机写一份ESP日志。`0`或不给=动作模式 |
| `gk3.dispatch` | `0` / `1` | BCB分派与异常进执行端的开关，缺省`1`（编译期`DISPATCH_DEFAULT`）；`0`只用于调试 |
| `gk3.slot` | `a` / `b` | 强制启动这一槽（调试用）；动作模式下不扣`tries`、不跳转`noslot`/`merging`/`bootloop`，仍更新GK3记录并写ESP日志 |
| `gk3.hint` | `a` / `b` | BCAB无效时启动的槽；缺省取记录里的`last_slot`，再没有就是`_a` |
| `gk3.action` | `fastboot` / `menu` | 直接进执行端（`why=fastboot`/`menu`），不看分派开关、不碰BCB；执行端不可用时fail-open；带它的条目是专用条目（§5.7） |
| `gk3.fbtcp` | `0` / `1` | 原样传给执行端，打开TCP 5554（开发用，不认证） |
| `gk3.initrd` | ESP上的路径 | 第三方Recovery：用这一份initrd、`boot_x`的内核启动（§5.8），带它的条目是专用条目；与`gk3.action`同时给出时判非法 |
| `gk3.touchmap` | `0`–`7` | 启动菜单的触摸坐标映射，缺省`0` |
| `gk3.menudebug` | `0` / `1` | 启动菜单底部显示触摸原始坐标（校准`touchmap`用） |
| `gk3.menupick` | `android` / `recovery` / `fastboot` / `fox` / `other` / `poweroff` | 本次运行中第一次要显示的菜单（按键调出的菜单或fail-open菜单）不画，当作选了这一项；给出时视为按键触发（QEMU测试用：QEMU里没有PMIC） |

### 5.2 选槽与BCB分派

1. **提示槽**：`gk3.hint`给出时用它；否则取记录里的`last_slot`（第二级每次启动Android时写入）；都没有就是`_a`。
2. **正常选槽（`gk3_select_slot`）**：
   - BCAB的CRC或头字段无效：启动提示槽，不写BCAB，记`event=bcab_invalid`（HAL随后重建BCAB）。
   - BCAB有效：选`priority`最高的可启动槽（平手取`_a`）。最高优先级的槽不可启动而另一槽可启动时：VAB `merge_status == MERGING`则拒绝回落（`GK3_SEL_MERGING`），否则回落到另一槽，记`event=fallback`。两槽都不可启动：`GK3_SEL_NOSLOT`。
3. **扣减`tries_remaining`**：选中的槽`successful_boot == 0 && tries_remaining > 0`时，动作模式下减1、重算CRC32写回BCAB并读回核对；写不进去就fail-open。已标成功的槽BCAB逐字节不动。
4. **BCB分类与分派（`gk3_bcb_classify` / `gk3_dispatch_plan`）**：
   - `command`为空：正常启动Android。
   - `bootonce-bootloader` / `boot-fastboot`：进执行端（`why=bootloader` / `why=fastboot`），进入之前清空BCB。
   - `boot-recovery`：解析`recovery`字段（首行跳过程序名）：
     - 含`--fastboot` → `why=fastboot`（进入之前清空BCB）。
     - 含`--wipe_data`、`--prompt_and_wipe_data`或其他参数，且选中槽的`boot_x`带recovery（见第6条）→ 不加`androidboot.force_normal_boot=1`启动该`boot_x`，即进入AOSP recovery；BCB保持原样，由recovery执行请求后清除；不扣`tries_remaining`，不计`boot_streak`。同一份BCB（按SHA-1）连续交给recovery满3次仍未清除，第4次先清空BCB、进执行端菜单（`why=recovery_loop`）并记`recovery_loop`事件；执行端不可用时由第二级清空BCB、记同一事件后正常启动Android。两种情况下分派计数都清零。
     - `boot_x`不带recovery（旧结构，或无法识别）时：含`--wipe_data` → `why=wipe`（保留BCB，交由执行端擦除后清理；同一份BCB连续分派满3次仍未清除，第4次由第二级清空并记`wipe_failed`）；含`--prompt_and_wipe_data` → `why=prompt_wipe`（保留BCB，交由执行端的RescueParty界面处理）；其他参数 → `why=recovery`（进入之前清空BCB）。
   - `boot-quiescent`或未知的非空命令：清空BCB并记`bcb_dropped`，正常启动Android。
   - **首跑迁移（`gk3_rec_migrate`）**：分派开着而GK3记录没有`migrated`位时，`misc`里的历史BCB只清空、不执行，置`migrated`位并记`migrated`事件（清掉的BCB另记`bcb_dropped`），防止升级之前遗留的`--wipe_data`在升级后意外触发擦除。
   - 分派关着时只记录看到的BCB（`bcb_ignored`，同一份只记一次），不消费。
5. **进执行端的其他情形**：两槽都不可启动（`why=noslot`）、合并中不许换槽（`why=merging`）、已确认的槽连续`GK3_BOOTLOOP_THRESHOLD`次没有开机完成（`why=bootloop`）。执行端缺失或读不出时记日志、照常启动Android，不消费BCB；`noslot`、`merging`时Android也无法启动，fail-open。用户自己选的执行端（启动菜单的刷机模式、`gk3.action`专用条目）不可用时同样fail-open，不改启动Android，试启动版本上这也把试启动标成失败（§5.6第2步，`fastboot.img`属于版本目录）；BCB与`bootloop`不在此列：BCB不消费，fail-open会在每次开机重现。进执行端的那一次不扣`tries`、不加`boot_streak`。
6. **`boot_x`是否带recovery（`gk3_ramdisk_scan`）**：ROM以`BOARD_USES_RECOVERY_AS_BOOT`构建时，`boot_x`的ramdisk就是recovery的ramdisk，正常启动用的文件位于其中的`first_stage_ramdisk/`。first stage init只在cmdline带`androidboot.force_normal_boot=1`时切入该目录启动Android，否则进入recovery；旧结构的ramdisk没有这个目录，带上该参数反而无法启动。按AOSP的约定，`boot_x`自身的cmdline不含这个参数，由引导程序决定是否添加。第二级因此解压ramdisk、查看文件名：
   - 正常启动只看`first_stage_ramdisk/`，有则追加该参数（与first stage init的判据相同）。
   - recovery类请求还要求根目录下有`system/bin/recovery`，两者都有才交给recovery，否则照旧进执行端。
   - 直连条目不经过第二级，写这些条目的程序按同一判据（同一个`gk3_ramdisk_scan`）在`options`里加上该参数：执行端`flash:boot_x`后的ESP同步（§6.5）与旧版OTA postinstall。
   - 支持gzip（缺省）、lz4 legacy（`BOARD_RAMDISK_USE_LZ4`）与不压缩的newc cpio；多个gzip成员、多份cpio首尾相接时按内核解initramfs的方式依次读取。修改ramdisk的压缩方式之前须先让第二级支持新格式，否则会按旧结构处理：正常启动不加该参数，启动后进入的是recovery。
   - 解压使用64 KiB环形窗口，要找的文件名都已见到即停止；不核对gzip的CRC32（整份`boot_x`已核对过SHA-1）。mkbootfs按名字排序写入条目，`first_stage_ramdisk/`排在前面，正常启动只需解压几KB。
7. **动作模式的GK3记录**：`boot_streak +1`（开机完成由HAL清零），回落、BCB等事件追加进事件环，写入`last_slot`，清零停用字段，第二级版本块其余字节原样带过；写后读回，写不进去只记日志、照常启动（记录是参考信息）。

### 5.3 `boot_x`损坏时换槽

动作模式、未强制槽、不是第三方Recovery、选槽结果为正常启动时，第二级在写BCAB之前读入整份`boot_x`、校验SHA-1(id)并检查内核、ramdisk与dtb，错误分两类：

- **内容错误**（头解析失败、头版本不是2、`total_size`不合理、SHA-1(id)不符、内核不是PE、没有ramdisk、FDT无效）：记`boot_corrupt`事件，在BCAB里把该槽标为不可启动（`SetSlotAsUnbootable`），重新选槽（可能得到另一槽、`noslot`或`merging`），即使没有扣`tries`也写BCAB。另一槽也是内容错误时同样标记，结果为`noslot`。
- **读取错误**（GPT里没有`boot_x`、分配内存失败、I/O错误）：可能只是这一次的故障，不写BCAB、不换槽，fail-open。标记是持久的，误标会把完好的槽永久换成另一槽，而另一槽可能是更旧的Android。
- 试启动版本（`gk3.trial=1`）发现内容错误时不写BCAB：把试启动标为失败（aux 7），预置`LoaderEntryOneShot`（§5.7）后冷复位，由第一级改加载当前版本、按同样的规则判断。新第二级的判断若有误，回到当前版本也撤不回BCAB里的标记。这次开机外层读到`LoaderEntryOneShot`时已经删除了它（这次可能就是按它进来的），不再预置的话，复位后外层启动自己的默认项；默认项是别的系统时，Android要等用户手动选择。

观察模式只记"会怎么做"。

### 5.4 交接与cmdline

1. **读取并校验`boot_x`**：从唯一定位的目标盘读取`boot_a`或`boot_b`，校验Android Boot Image Header v2，提取kernel、ramdisk、dtb，并按AOSP `mkbootimg`的规则对5个分段（`kernel`、`ramdisk`、`second`、v1起的`recovery_dtbo`、v2的`dtb`）逐段哈希`data || le32(size)`，计算SHA-1并与头部的`id[0..19]`比对。
2. **安装DTB与initrd**：dtb拷贝至`EfiACPIReclaimMemory`并以`InstallConfigurationTable(&EfiDtbTableGuid, ...)`注册；在新句柄上安装`EFI_DEVICE_PATH_PROTOCOL`（`LINUX_EFI_INITRD_MEDIA_GUID`）与`EFI_LOAD_FILE2_PROTOCOL`，由内核EFI Stub回调读取initrd（启动Android时为`boot_x`的ramdisk，进执行端时为本版本目录的`fastboot.img`，第三方Recovery时为ESP上的那一份）。
3. **拼接cmdline**：
   - Android（`gk3_cmdline_android`）：以`boot_x`内置的cmdline为底，去掉冲突的键后追加`androidboot.slot_suffix=_<a|b> androidboot.bootloader=gk3boot-<版本> androidboot.gk3boot.event=<...> [androidboot.gk3boot.s1=<第一级版本> androidboot.gk3boot.dir=<版本目录>] [androidboot.gk3boot.trial=1] [androidboot.gk3boot.s1why=<原因>] androidboot.gk3boot.mode=<observe|action> [androidboot.gk3boot.streak=<N>] [androidboot.gk3boot.dispatch=1] [androidboot.serialno=<整机序列号>] [androidboot.force_normal_boot=1] [drm_client_lib.active= quiet]`。`s1`、`dir`只在经第一级启动时出现，`trial`只在试启动时出现，`s1why`只在有`gk3.s1why`时出现。`boot_x`内置cmdline里的`androidboot.force_normal_boot`总是去掉，只在`boot_x`带recovery且不是进入recovery时追加（§5.2第6条）。`drm_client_lib.active=`（值留空）与`quiet`只在正常启动Android时追加，`boot_x`内置cmdline里已有的键照它的（§5.10）。
   - 执行端（`gk3_cmdline_fastboot`）：去掉`androidboot.*`与`init=`，追加`panic=10 gk3.mode=fastboot gk3.why=<...> gk3.slot=<a|b> gk3.bootver=<版本> gk3.disk=<misc的PARTUUID> gk3.esp=<ESP的PARTUUID> [gk3.dispatch=1] [gk3.fbtcp=1] [gk3.serialno=<整机序列号>]`。
   - 整机序列号：启动时从固件的SMBIOS表取（`core/src/smbios.c`），先Type 1再Type 3，取舍规则与`device/huawei/gaokun3/bin/gaokun3-serialno.sh`相同。init把`androidboot.serialno`转成`ro.boot.serialno`与`ro.serialno`，recovery不挂载vendor，也靠它得到序列号；执行端用`gk3.serialno`作USB序列号与`getvar serialno`。取不到可用的值时不传，执行端用缺省值`gaokun3`。
4. **启动内核**：对kernel切片调用`LoadImage`（设备路径为含`GK3_PAYLOAD_GUID`的Vendor Media Device Path），把UTF-16LE的cmdline设为`LoadedImage->LoadOptions`，再`StartImage`。看门狗随内核EFI Stub调用`ExitBootServices`自动关闭。交接返回时fail-open。

### 5.5 启动菜单

**触发**：只在动作模式的正常入口上（不是观察模式、不是专用条目）。读键在第二级一开始：画完开机Logo之后、找盘之前（`efi_main`的`menu_wanted`）；菜单本身在选槽之后、分派之前显示。开机时按着电源键再按音量键（任一）才显示：电源键没按着时只读一次电源键、不等待；按着时每10 ms读一次键，最多2秒，期间按下音量键即显示菜单，电源键先松开则立即继续启动。判定在`core/src/keys.c`（`gk3_keys_menu`，主机单测），读键在`efi/lib/gk3keys.c`：电源键与音量下经PwrOn协议，音量上经PmicGpio协议，找不到协议或读取出错时按"未按"处理。三个键的读数都用`gk3probe.pon`上机核对过：音量键12-09，电源键12-13。电源键读到的是实时电平，不是锁存值（只在按住期间为1）；同时按住电源键与音量下约3秒，没有引起复位或关机。

**菜单项**（只列当时走得通的项；可用条件只在菜单要显示时计算）：

| 项 | 条件 | 动作 |
|---|---|---|
| 启动 Android / Start Android | 总是 | 照常往下走（选槽、扣`tries`、写记录、交接） |
| 恢复模式 / Recovery | 选中槽的`boot_x`可用，且ramdisk同时有`first_stage_ramdisk/`与`system/bin/recovery` | 启动`boot_x`里的recovery；不碰BCB、不扣`tries`、不计`boot_streak` |
| 刷机模式 / Fastboot | 本版本目录有`fastboot.img`，且至少一个槽的`boot_x`可用 | `why=fastboot`进执行端；`fastboot.img`读不出、不是gzip或两槽的内核都读不出时fail-open（§5.6） |
| 第三方 Recovery / Third-party recovery | `EFI/gk3recovery/ramdisk.img`存在，且选中槽的`boot_x`可用 | 等同`gk3.initrd=EFI/gk3recovery/ramdisk.img`（§5.8） |
| 其他系统 / Other systems | 外层的`LoaderFeatures`有bit1（`CONFIG_TIMEOUT_ONE_SHOT`） | 写`LoaderConfigTimeoutOneShot=menu-force`（`NV|BS|RT`，UCS-2加结尾NUL，写后读回）后冷复位，外层显示菜单、不倒计时（EC开机看门狗仍在开机约60秒时到期，§5.5：外层为systemd-boot时总是如此，为Visor时只在无人操作时）；写不进去时留在菜单里，上方显示"无法设置启动管理器变量" |
| 关机 / Power off | 总是 | 这次运行预置过`LoaderEntryOneShot`且它仍是写下的值时先删除（§5.7），然后`ResetSystem(EfiResetShutdown)` |

**输入**：画出菜单后关闭看门狗；等三个键全部松开（最多10秒），清空ConIn，读一次触摸状态作为基准，然后才接受音量键、电源键、回车、空格与触摸。连续300秒没有输入时清屏并关机（不是冷复位）。没有GOP时按键调出的菜单直接启动Android。菜单上的中文必须写在`efi/boot/menu.c`的字符串里：`mkfont.py`只从这个文件挑选字形。

**EC开机看门狗**：固件每次开机以60秒武装EC的开机看门狗（EC命令0x55），从内部存储启动时只在`ExitBootServices`时停止；到期后平板先收到一次电源键事件（扫描码0x0102，菜单把它当作确认），随后关机再开机（推断是EC按住了电源键，直到PMIC的长按关机）。按键调出的菜单与fail-open菜单（§5.6）都是等人处理的状态，画出后就停止它，之后不再武装：菜单可以一直等，没人操作时由300秒无输入关机收尾。fail-open菜单不停止的话，那次电源键会选中"启动 Android"冷复位重试，没人操作时每约一分钟重启一次。停止命令经高通I2C协议的实例16发给EC（`efi/lib/gk3ecwdt.c`；帧、回包校验与重试在`core/src/ecwdt.c`），每次开机只发一次，只在有华为触摸启动协议的固件上发送；发送失败只记日志，此时菜单仍会在开机约60秒时（从固件武装起算）被打断。

### 5.6 fail-open

可恢复的处理（换槽、进执行端）都做过之后仍无法启动Android时（执行端不可用、`boot_x`都已损坏或无法读取、交接返回、选项不合法、未找到盘等），第二级：

1. 记日志并写入ESP（§5.9），屏幕上显示原因。
2. 这次是试启动版本、不是观察模式且记录可写时，把试启动标成失败（事件15，aux 4）。
3. 有GOP时显示fail-open菜单：上方为标题"无法启动 Android / Android cannot be started"与原因（ASCII，按屏宽折行，最多4行），下方为§5.5中当时可用的项。"启动 Android"在这里表示重试：预置`LoaderEntryOneShot`（§5.7）后冷复位。选恢复模式、刷机模式、第三方Recovery后若再次失败，回到本菜单并换成新的原因。输入与300秒无输入关机同§5.5。
4. 没有GOP时原因已在ConOut上，关闭看门狗与EC开机看门狗（§5.5），60秒后关机。

除了用户选择的项，fail-open不冷复位、不返回外层（返回或复位都会让外层再次启动我们，无人值守时形成重启循环），也不把`LoaderEntryOneShot`写成别的条目。观察模式同样写日志、显示菜单，但不写`misc`；用户选的项要写变量时照常写。

### 5.7 预置`LoaderEntryOneShot`

交给`boot_x`里的recovery、执行端、第三方Recovery之前，fail-open菜单里"启动 Android"冷复位之前，试启动版本发现`boot_x`内容损坏、标失败后冷复位之前（§5.3），以及动作模式下还在验证的开机（第一级的试启动`gk3.trial=1`，选项解析完、画Logo之前就写；这次扣了选中槽的`tries`，即新槽还没有标记成功，写完BCAB就写），第二级把`LoaderEntryOneShot`写成外层这次开机写下的`LoaderEntrySelected`（属性`NV|BS|RT`，写后读回），从那里重启（例如恢复出厂设置之后）或中途崩溃仍回到这个条目，不会进入外层的默认项。外层读到`LoaderEntryOneShot`就删除它，所以每次开机都要写；同一次运行里已经写过、值还在时不再写。

不写的情况（只记日志）：外层的`LoaderFeatures`没有bit3（`ENTRY_ONESHOT`）；没有`LoaderEntrySelected`或它不是ASCII；条目是专用条目（带`gk3.action`或`gk3.initrd`）：它的ID就是专用条目自己，从执行端重启会再次进入执行端。写不进去时记异常日志，照常交接。已经验证过的正常启动不预置：Android里的普通重启进外层的默认项，只有必须交给gk3boot的重启（misc里有待执行的BCB、新槽验证中、OTA装好等着启动）由HAL在关机钩子里写；还在验证的开机预置的值由HAL在开机完成时删除（值仍等于`LoaderEntrySelected`、且下一次重启不必交给gk3boot时；与关机钩子在misc的`flock`下串行），所以开机过程中崩溃时外层回到这里扣次数、回落，开机完成之后的重启照常进外层的默认项。在启动菜单或fail-open菜单里关机时，撤销这次运行写下的值。已知限制：试启动版本在解析完选项之前就卡死或复位（第一级`StartImage`到这里的一段）时，外层仍启动它的默认项。

关机时撤销：不撤销的话，下一次按电源键外层直接启动这个条目，而不是它的默认项。`LoaderEntryOneShot`仍等于`LoaderEntrySelected`时删除它，否则不动。

- 在执行端里关机（主菜单的Power off、Fastboot的`shutdown`（`powerdown`）命令、空闲关机）之前，`/init`在后台运行`gk3-fastbootd --clear-oneshot`，两者的数据逐字节相同时删除。子命令开头调用`alarm(5)`，5秒内没有结束时由`SIGALRM`结束，`/init`记下退出码142。`SIGALRM`只在进程处于可中断的等待中（例如等待efivarfs的锁）或返回用户态时生效：uefisecapp的调用本身卡住时，进程处于不可中断的等待中，`SIGALRM`无法结束它；调用较慢、超过5秒才完成时，进程在系统调用返回时才结束，这时`LoaderEntryOneShot`可能已删除。所以`/init`最多等6秒，到时不论结果都执行`poweroff -f`，没等到时记一行日志。`efivarfs`没有挂载时不检查，只记一行日志。
- 第二级预置之后交接失败、在fail-open菜单里关机（选择关机、300秒无输入、没有GOP时60秒后）之前，第二级自己删除这次写下的值；它已被改写时不动，删除失败时记异常日志，照常关机。
- 冷复位之前不撤销（fail-open菜单的"启动 Android"与"其他系统"、试启动版本标失败后）：复位后外层读到它就删除，重试与试启动标失败后要回到的正是这个条目。

已知限制：AOSP recovery与第三方Recovery里关机时无法撤销（它们不经我们的代码），下一次开机进入预置的条目。

### 5.8 第三方Recovery

第三方Recovery（TWRP、OrangeFox等）不在任何boot分区里，是ESP上的独立ramdisk。普通A/B设备的bootloader按BCAB选槽并把`androidboot.slot_suffix`注入cmdline，recovery拿到的槽必然等于设备实际的活跃槽；而写死在独立条目里的`androidboot.slot_suffix`在OTA换槽之后不会更新，recovery会按过时的槽读取逻辑分区元数据，挂载失败（内核报`bad geometry: block count X exceeds size of device`）。

第二级因此把槽的决定收回自己：

- 入口有两个：启动菜单的"第三方 Recovery"（固定路径`EFI/gk3recovery/ramdisk.img`），以及带`gk3.initrd=<ESP路径>`的专用条目。
- 用同一套BCAB选槽结果决定槽位并注入`androidboot.slot_suffix`；内核与DTB取自当前槽的`boot_x`，跟着OTA更新；initrd取ESP上的那一份。
- 不碰BCB、不扣`tries_remaining`、不计`boot_streak`，不追加`androidboot.force_normal_boot`。
- 路径按UEFI规则规范化（`gk3_esp_path()`，`core/src/cmdline.c`）：开头的斜杠可有可无，分隔符`/`与`\`都认，连续的分隔符折叠为一个；以分隔符结尾、空路径段、非ASCII都判非法，放不下时返回`GK3_ENOSPC`，不会给出被截断的路径。
- initrd只认gzip压缩的cpio，且不超过64 MiB；读不到或格式不符时fail-open。

### 5.9 ESP日志

日志写入`EFI/gk3boot/log/boot-0.txt`至`boot-999.txt`（不覆盖旧文件，满1000个后只显示在屏幕上）。观察模式每次开机写一份；动作模式只在异常时写（回落、BCAB无效、BCB未消费、进执行端或recovery、fail-open等），之前的经过从内存缓冲一并写入。正常启动Android时动作模式对ESP零写入，屏幕上也不输出文字。

### 5.10 开机画面

目标是从按电源键到Android开机动画全程保持固件的开机Logo，屏幕上不出现文字。

- **重画Logo**：第二级一开始就按ACPI BGRT在原位重画固件的开机Logo（`efi/boot/logo.c`；找表与解码在`core/src/bgrt.c`）：Logo以外的区域涂黑，Logo画在固件画它的位置（越出当前GOP模式时居中，比屏幕大就不画），外层菜单或文字因此换回固件的画面。本次运行画过菜单时，交给Android或recovery之前再画一次。RSDP、XSDT与每一张BGRT都先核对签名、长度与校验和；XSDT列出的BGRT逐张核对（版本1、类型BMP、没有旋转、图片以`BM`开头），用最后一张合格的：MateBook E Go先列平台静态表里标着旋转的一张，最后才是开机Logo驱动装的那一张。BMP只认不压缩的24与32位，每次读取都落在文件头给出的大小之内。没有可用的BGRT或没有GOP时什么都不画。日志只进文件（`logo:`开头）；动作模式下fail-open菜单选定之后、交接之前不再往屏幕上打字（再失败时重新打开）。第一级不画，观察模式（`gk3.observe=1`）也不画：它在屏幕上打诊断文字。
- **内核不在屏幕上输出**：正常启动Android时cmdline追加`drm_client_lib.active=`与`quiet`。前者让内核不建任何DRM客户端，没有fbdev与fbcon，msm沿用固件画面（linux-patches的`msm.fw_handoff`）直到SurfaceFlinger第一次用显示；后者让内核的EFI stub不在固件控制台上打字。日志照样在dmesg里。recovery、第三方Recovery不追加（它们的界面是否依赖fbdev未确认），执行端有自己的cmdline、照常显示。

## 6. Fastboot与恢复执行端（`gk3-fastbootd`与`fastboot.img`）

### 6.1 分工

`fastboot.img`由第二级搭配当前槽`boot_x`中的Android内核拉起，分两层：

- **`/init`（PID 1，POSIX shell + `gk3-fbi`静态辅助程序）**：挂载`proc`/`sys`/`devtmpfs`/`configfs`/`functionfs`与`efivarfs`，持有`wake_lock`防止休眠，配置USB角色（`/sys/class/usb_role/a600000.usb-role-switch/role`）与ConfigFS Gadget（`0x18d1:0x4ee0`），加载Terminus 32×16字体并在`tty0`渲染文本菜单，监听按键（音量上/下、电源键、键盘盖的方向键/回车/Esc），管理`gk3-fastbootd`的生命周期，无主机连接且无按键操作满30分钟（`GK3_IDLE_TIMEOUT=1800`）时关机。
- **`gk3-fastbootd`（C11静态二进制）**：以`--usb-nosetup`向`$GK3_FFS/ep0`写入FunctionFS描述符（`/init`看到`ep1`后绑定UDC `a600000.usb`），处理Fastboot协议命令、分区擦写、LP元数据解析与ESP同步；另提供`/init`调用的子命令。

### 6.2 `/init`与`gk3-fastbootd`的接口

`/init`停掉常驻实例之后才调用子命令（同一块盘只有一个写者），子命令的stdout只有一两行英文，`/init`原样显示在界面上。输入为`/init`导出的环境变量`GK3_WHY`、`GK3_SLOT`、`GK3_DISK`、`GK3_BOOTVER`、`GK3_FFS`、`GK3_UDC`、`GK3_RUN`（前四个是cmdline里的同名值），其余键由`gk3-fastbootd`自己读`/proc/cmdline`；状态文件为`$GK3_RUN/fastbootd.status`。

常驻实例`gk3-fastbootd --usb-nosetup`不直接调用`reboot(2)`，而是用退出码把生命周期操作交还给`/init`：

| 退出码 | 触发条件 | `/init`的动作 |
|---|---|---|
| `0` | `fastboot reboot`；或`gk3.dispatch=1`时的`reboot-bootloader`/`reboot-fastboot`/`reboot-recovery`（守护进程已先写好对应的BCB） | 解绑UDC → `sync` → `reboot -f` |
| `10` | `fastboot shutdown` / `powerdown` | 解绑UDC → `efivarfs`已挂载时在后台执行`gk3-fastbootd --clear-oneshot`，最多等6秒（§5.7） → `sync` → `poweroff -f` |
| `11` | `gk3.dispatch=0`时的`reboot-bootloader` / `reboot-fastboot` | 原地重启`gk3-fastbootd`并重新绑定UDC（软重新枚举），不写BCB |
| `12` | `gk3.dispatch=0`时的`reboot-recovery` | 停止协议并切回主菜单 |
| `1` / 其他 | 传输初始化失败或异常退出 | 自动拉起，60秒内连续失败3次则停止并在界面显示`STOPPED` |

子命令：

| 子命令 | 退出码 |
|---|---|
| `--wipe-data` | `0`=已擦除并清空BCB；`3`=免确认的条件不成立，需在界面二次确认（随后调用`--wipe-data --confirm`）；`4`=被VAB守卫拒绝；`5`=I/O错误或盘的唯一性校验失败 |
| `--clear-bcb` | `0`=BCB已清空（写后读回）；`5`=同上 |
| `--loader-menu` | `0`=已写入`LoaderConfigTimeoutOneShot=menu-force`；`5`=写不进去（stdout写明原因）；`142`=5秒内没有结束，被`SIGALRM`结束（同`--clear-oneshot`），`/init`按写不进去处理；调用较慢、超过5秒才完成时变量可能已写入，下次重启时外层显示一次不倒计时的菜单。不碰盘 |
| `--clear-oneshot` | `0`=`LoaderEntryOneShot`等于`LoaderEntrySelected`、已删除（unlink之后再确认不在），或不需要删除（没有`LoaderEntryOneShot`、没有`LoaderEntrySelected`、两者不同）；`5`=读不了或删不掉；`142`=5秒内没有结束，被`SIGALRM`结束（这时`LoaderEntryOneShot`可能已删除；uefisecapp的调用本身卡住时无法结束，见§5.7）。`/init`在每次关机之前调用、最多等6秒（§5.7），返回非0或没等到时只记日志，照常关机。不碰盘 |

### 6.3 主菜单

主菜单的项：Reboot to Android、Restart fastboot（或Start fastboot）、Factory reset、Show log、Other systems、Power off。

- **Other systems**：`/init`在启动时挂载`efivarfs`（挂载点不在即不是EFI启动，不等待；uefisecapp晚于`/init`注册时每100 ms重试，最多5秒，仍失败只记日志），`gk3-fbi bli`报告外层的`LoaderFeatures`有bit1时才列出此项。选中后由`gk3-fastbootd --loader-menu`写入变量，成功则重启，外层显示菜单、不倒计时（EC开机看门狗的限制同§5.5"其他系统"一项）；写不进去时留在主菜单并显示原因，守护进程重新启动。
- 变量的写法与HAL相同：文件已存在时先清除`FS_IMMUTABLE_FL`，再以一次`write()`写入"4字节属性 + 数据"，读回比对属性的低3位与数据，最后恢复`FS_IMMUTABLE_FL`。
- `gk3-fbi bli`只读，打印一行`features=0x<十六进制> selected=<条目ID>`；`efivarfs`没有挂载时退出码为1。
- 离开菜单回Android之前，`why=recovery`、`prompt_wipe`、`recovery_loop`的BCB由执行端清除；`why=wipe`只在用户明确拒绝擦除时清除。第二级交给执行端之前预置了`LoaderEntryOneShot`时，从执行端重启回到这个条目；没有预置（专用条目、外层不支持`ENTRY_ONESHOT`、写入失败等，§5.7）时外层启动自己的默认项。

### 6.4 Fastboot命令与安全守卫

- **查询变量（`getvar`）**：标准变量（`version`、`version-bootloader`、`product`、`serialno`、`secure`、`unlocked`、`is-userspace=yes`、`max-download-size`、`slot-count`、`current-slot`、`has-slot:*`、`slot-successful:*`、`slot-unbootable:*`、`slot-retry-count:*`、`partition-size:*`、`partition-type:*`、`is-logical:*`、`super-partition-name`、`snapshot-update-status`、`battery-voltage`、`battery-soc`、`battery-soc-ok`）与诊断变量（`gk3-fastbootd-version`、`gk3-why`、`gk3-disk`、`gk3-disk-ok`、`gk3-disk-error`、`gk3-entry`）。
- **刷写白名单（`flash:<分区>`）**：只允许写入`boot_a`、`boot_b`（或`boot`，自动补当前槽）、`super`、`userdata`、`metadata`，支持raw与Android sparse格式（先整包校验chunk边界与总块数再写入，写后`fsync`、`POSIX_FADV_DONTNEED`并读回比对）。不在白名单内的分区（UEFI固件分区、ESP、`misc`、逻辑分区名等）一律拒绝。
- **`flash:boot_x`**：写入之前校验Boot Image Header v2与SHA-1(id)；写入分区并读回校验后按§6.5同步ESP。
- **`flash:super`与`set_active`**：
  - 刷写`super`首片（偏移`< 1 MiB`）后解析LpMetadata，若当前active槽没有逻辑分区而另一槽有，则按`set_active`的规则切换active槽。
  - `set_active:<a|b>`要求：①VAB状态不是`MERGING`；②目标槽`boot_x`为SHA-1校验通过的有效`boot.img`；③`super`的LpMetadata中目标槽至少有一个后缀为`_<x>`的逻辑分区；④目标槽当前可启动，或本会话刚刷写过`boot_x`。只改BCAB，不看、不改ESP。
- **恢复出厂与擦除（`erase:userdata|metadata` / `--wipe-data`）**：`boot_x`带recovery时，Android发起的清除数据由recovery执行（§5.2）；这里的流程用于`boot_x`为旧结构、recovery连续3次未完成请求（`why=recovery_loop`后从菜单选择），以及用户从菜单手动选择：
  - VAB守卫：`merge_status == MERGING`或处于待验证新槽的`SNAPSHOTTED`状态时拒绝擦除，清空BCB中的wipe请求并在GK3记录中写入`refused_merging`事件。
  - 免确认的条件：`gk3.why=wipe`、GK3记录已有`migrated`标记、`dispatch_why == GK3_BCB_WIPE`且`dispatch_count > 0`、BCB确为wipe且其SHA-1与第二级分派时记录的`dispatch_digest`一致。满足时自动擦除并重启；从菜单手动进入、未迁移或摘要不一致时返回退出码`3`，由`/init`显示二次确认界面（默认高亮`Cancel`）。
  - 擦除顺序：对`userdata`执行`BLKDISCARD`并将首尾各1 MiB写零、读回，对`metadata`整块写零、读回；两个分区都确认完成后最后清空BCB，中途断电后下次进入会重新擦除。

### 6.5 ESP

- **认ESP**：只在目标盘上找。cmdline有`gk3.esp=<PARTUUID>`（第二级总会给出它自己所在的ESP）时只认这个分区，能挂载为vfat即可，不看内容；没有时候选为类型是EFI System或开头是FAT引导扇区的分区，须有第一级`EFI/gk3boot/gk3boot.efi`，恰好一个才使用。不依赖`loader/entries`。
- **`flash:boot_x`之后的同步**：只在该槽的直连条目`<32位小写十六进制>-android-<x>.conf`存在时做（迁移尚未完成的旧布局，§2.3）。这是执行端唯一还读`loader/entries`的地方：直连条目必须恰好一个，它的`linux`行必须是`/<mid>/android/slot_<x>/Image`；同步时原子更新`/<mid>/android/slot_<x>/{Image,ramdisk.img,gaokun3.dtb,cmdline.txt}`与条目的`options`（`boot.img`的cmdline + `androidboot.slot_suffix=_<x>`，ramdisk带recovery时另加`androidboot.force_normal_boot=1`）。没有直连条目时INFO `ESP: no direct entries, nothing to sync`，不算失败。
- 执行端不读、不改`loader/loader.conf`：默认项由外层与Android里的设置管理。

## 7. Android侧集成

| 组件 | 路径 | 与本仓库的关系 |
|---|---|---|
| `boot_control` HAL扩展 | `device/huawei/gaokun3/boot_control/` | 开机完成后清零`boot_streak`、取出未通知的事件；按§4.5提交或作废试启动、改写指针文件、删除登记文件、回收版本目录，并完成从0.3.0布局迁移后的清理；开机完成时删除第二级为还在验证的开机预置的`LoaderEntryOneShot`，必须交给gk3boot的重启（BCB待执行、新槽验证中或等着启动）在关机钩子里写它；导出外层的条目与默认项，处理系统设置发来的"重启到引导菜单"、"重启到指定的系统"与"默认系统"请求 |
| OTA postinstall | `device/huawei/gaokun3/bin/gaokun3-ota-postinstall.sh` | 把ROM自带的版本写入`EFI/gk3boot/<版本>/`并写登记文件；从0.3.0布局迁移时另写第一级、`gk3-android.conf`、指针文件并改写旧入口条目（§2.3） |
| 安装器 | [installer](https://github.com/gaokun3-dev/installer) | 写入外层、第一级、单一条目、安装器锁定的版本目录与指针文件，用`gk3_misc_build_install`初始化`misc` |

HAL经已挂载的`efivarfs`读写BLI变量；ROM里的`ro.boot.gk3boot.*`来自第二级追加的`androidboot.gk3boot.*`（§5.4）。

## 8. 构建与测试

### 8.1 宿主单元测试

```bash
# 编译libgk3core、gk3-misc与fastbootd并运行全部宿主测试（libgk3core 933条断言，含按键判定、第二级版本块、第一级的决定与EC开机看门狗）
make check

# gk3-misc init与子命令的独立校验
make misc-test

# fastbootd中不碰盘的部分（SHA-256 / sparse / LP元数据，32条断言）
make fbd-unit
```

- `make upstream`（`make check`的一部分）与AOSP的`libboot_control.cpp`逐字节对照，需要先运行`bash scripts/clone-refs.sh`克隆上游参考（也可用`make REFS=<目录>`指定），缺少时跳过。
- `make freestanding`（`make check`的一部分）确认UEFI侧用到的`libgk3core`目标文件不依赖libc。
- boot_control HAL的宿主场景测试与OTA postinstall的多shell测试测的是设备树代码，位于gaokun-android的`device/huawei/gaokun3/tests/`。

### 8.2 UEFI、容器与QEMU端到端测试

```bash
# gk3probe.efi：AAVMF + systemd-boot + NVMe下的硬件探针（五个场景）
bash scripts/test-probe.sh

# 第一级与第二级：QEMU端到端（缺省51个场景；GK3_BOOTIMG给出实机镜像时另有real，GK3_VISOR_EFI给出Visor时另有visor-*）
bash scripts/test-boot.sh

# gk3-fastbootd：协议、白名单、sparse、LP、VAB守卫、ESP与子命令（静态版、ASan/UBSan版各311项）
bash scripts/test-fastbootd.sh

# fastboot.img：QEMU下的11个界面、USB枚举与按键场景
bash scripts/test-initramfs.sh

# 第二级 + fastboot.img + gk3-fastbootd的端到端场景（exec-*），all为test-boot.sh的全部场景加exec-*
bash scripts/test-executor.sh all
```

- QEMU场景的测试盘由`qemu/fixture.py`生成。`--layout s1`为新布局：外层systemd-boot（`timeout 0`）、第一级、版本目录、指针文件、`gk3-android.conf`，场景给出第二级选项时另有排在最前的测试条目`gk3-s1test.conf`；`--layout legacy`为0.3.0的旧布局，用v0.3.0发布版的`gk3boot.efi`（`qemu/fetch-legacy-efi.sh`按sha256从release取得）。场景列表与各自的判据见`qemu/run-boot-tests.sh`的开头，分为观察模式、动作模式与BCB分派、`boot_x`损坏、recovery放在boot里、启动菜单与fail-open、两级加载（`s1-*`）、从0.3.0迁移（`legacy-*`）、执行端（`exec-*`）、外层换成Visor（`visor-*`）几组。
- 需要启动Linux的场景在`boot_x`里放Debian的通用arm64内核（`qemu/fetch-test-kernel.sh`，或用`GK3_TEST_KERNEL`给出）与测试initramfs，它的`/init`打印cmdline、dtb与initrd的标记后关机，判定脚本据此核对交接的结果。
- QEMU里没有PMIC，启动菜单只能用`gk3.menupick`进入；按键判定由主机单测覆盖。fail-open菜单不给`gk3.menupick`时会画出来，`failopen-keys`经串口输入方向键与回车选择菜单项。
- `GK3_VISOR_EFI`给出Visor fork的`visor_aa64.efi`时另跑`visor-*`：外层换成Visor（`fixture.py mkdisk --visor`，`boot.conf`按安装器写入的内容），核对Visor给出的条目ID、`LoaderEntryOneShot`时不显示菜单、`LoaderConfigTimeoutOneShot=menu-force`时显示菜单（第一级的终止路径与第二级的"其他系统"）。Visor的菜单不在串口上输出，判定读它写在ESP上的`\EFI\visor\boot.log`。
- `espfull`场景让ESP一个字节都不剩：建日志目录失败只记在屏幕上，照样交接（写日志失败不能妨碍启动）。
- gk3probe的条目带启动计数（`gk3probe+3.conf`），顺带验证`LoaderBootCountPath`；上机时用不带计数的文件名。
- 镜像与容器名带`fbd-`、`fbi-`等前缀，可用`GK3_DOCKER_PREFIX`再加前缀，与其他会话共用同一个docker时互不影响。

### 8.3 工具链与已知限制

- UEFI程序用gnu-efi（Debian包`gnu-efi`）构建，而不是EDK2：一个包、一条gcc命令就能把freestanding的`libgk3core`原样链接进来；EDK2要BaseTools与`.inf`/`.dsc`包装，而我们只用到几个协议结构体。只使用gnu-efi的头文件、crt0与libgnuefi（自重定位），不链接libefi（GUID、格式化、设备路径都在`efi/lib/gk3efi.c`里自己实现）。
- `efi/boot/handoff.h`引用的内核EFI Stub（libstub）行为出自kernel.org的源码，`refs/`里没有libstub的本地副本。
- 构建镜像与测试镜像是arm64的；x86_64宿主运行它们须先注册qemu-user的binfmt。

### 8.4 版本与发布

版本串由`scripts/version.sh`给出：HEAD正好是发布tag `vX.Y.Z`（预发布为`vX.Y.Z-rc.N`）时为`X.Y.Z`，其后的提交为`git describe`的形式（如`0.4.0-3-g0123456789ab`），工作树有未提交的改动时加`.dirty`。第一级与第二级的版本串相同（同一提交构建），进入`androidboot.bootloader=gk3boot-<版本>`、第一级的标记`gk3boot-stage1 <版本>`与ESP上的`EFI/gk3boot/<版本>/`。

本版是0.4.0的预发布（最近的tag为`v0.4.0-rc.2`，正式版`v0.4.0`尚未打）：两级加载（第一级ABI 1、记录版本块layout 1、登记文件格式1）、单一条目、启动菜单、`boot_x`损坏时换槽、执行端的Other systems，并删除了双系统功能（Windows由外层启动）。

`scripts/build-prebuilt.sh <输出目录>`先运行主机单测，再用与测试相同的arm64构建镜像编出`gk3boot.efi`、`gk3boot-stage1.efi`与`fastboot.img`，写入`version`，并核对两个EFI程序里的版本串：

- 工作树有未提交的改动时拒绝构建；构建镜像固定了编译器、binutils等包的版本，同一提交的产物逐字节相同。
- x86_64宿主上以模拟方式运行arm64镜像，须先注册qemu-user的binfmt（Debian/Ubuntu：`apt install qemu-user-static`）。
- 脚本不运行QEMU端到端测试，改动进入产物的源码时，打tag之前仍须按§8.2运行。

GitHub Actions（`.github/workflows/build.yml`，arm64 runner）在每次推送时运行`make check`并构建产物；推送`v*` tag时另外发布release，附带`gk3boot.efi`（第二级）、`gk3boot-stage1.efi`（第一级）、`fastboot.img`、`version`、`commit`（构建所用的提交）与`SHA256SUMS`。

### 8.5 使用方

- **ROM**：local manifest将本仓库钉在发布tag上、检出至`bootable/gk3boot`（`libgk3core`由Soong直接编译）；`device/huawei/gaokun3/prebuilt-gk3boot/`中的配置钉住同一版本与各产物的sha256，构建之前由下载脚本从release获取产物。
- **安装器**：安装器仓库以submodule `installer/backend/third_party/gk3boot`引用本仓库，按源码编入`libgk3core`。
