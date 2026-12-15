# `gk3boot`：两级启动入口与Fastboot执行端

本仓库实现gaokun3在UEFI固件（无Android ABL）下启动Android的程序：ESP上固定路径的第一级（构建产物`gk3boot-stage1.efi`，装为`EFI/gk3boot/gk3boot.efi`）、随ROM放在boot镜像second段里的第二级`gk3boot.efi`、主机与设备侧的`misc`分区工具`gk3-misc`、用户态Fastboot与恢复出厂执行端`gk3-fastbootd`及其initramfs（`fastboot.img`，构建时嵌进第二级），以及它们共用的盘上格式库`libgk3core`。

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
  → 第一级 \EFI\gk3boot\gk3boot.efi：A/B选槽、为未确认的槽扣tries、从这一槽boot_x的second段加载第二级
  → 第二级 gk3boot.efi（boot_x的second段）：BCB分派、启动菜单、交接
  → Android，或boot_x里的recovery、执行端（boot_x的内核 + 嵌在第二级里的fastboot.img）、第三方Recovery
```

- 外层只负责列出并启动系统。Android与外层之间只经过两样标准接口：安装器写入一次的BLS条目（§2.2），以及Boot Loader Interface（BLI）的EFI变量（`LoaderEntrySelected`、`LoaderEntryOneShot`、`LoaderConfigTimeoutOneShot`、`LoaderFeatures`等）。
- 第一级的路径与接口固定，很少更新：由安装器写入，ESP上的第一级缺失或第一级ABI较旧时由OTA的postinstall写入（§2.1）。第二级随ROM构建，放在boot镜像（头版本2）的second段里，`boot_a`、`boot_b`各一份，跟内核一起走A/B更新与回退（§4.5）。
- 第二级用Linux EFI Stub直接从`boot_a`/`boot_b`分区加载内核（§5.4）。ESP上不保存内核副本，也没有第二级：启动Android只用到ESP上的第一级。

### 1.2 目录结构

```text
.
├── core/                  # libgk3core：纯C11、零堆分配、宿主/UEFI/Android共用的盘上格式与决策库
│   ├── include/gk3core.h  # 单一公共头文件（小端读写、CRC32/SHA-1、GPT/BCB/BCAB/VAB/GK3记录、Boot Image、cmdline、选槽、
│   │                      #   分派、两级加载（第二级的标记、第一级的选槽与LoadOptions）、开机菜单的按键判定）
│   ├── src/               # 实现文件（s1.c：两级加载与last_slot；keys.c：按键判定）
│   └── Android.bp         # ROM构建时本仓库检出至bootable/gk3boot，供boot_control HAL与gaokun3-bootimg-extract静态链接
├── misc/
│   └── gk3-misc.c         # 命令行工具：dump / select / gpt / bootimg / init（--slot）
├── efi/
│   ├── lib/               # gk3efi（控制台、日志、文件、变量）、gk3disk（找盘、GPT、misc读写）、gk3bli（BLI变量与文件设备路径）、
│   │                      #   gk3keys（PMIC按键电平）、gk3ecwdt（停止EC开机看门狗）；第一级只用gk3efi、gk3disk与gk3bli
│   ├── stage1/            # 第一级（gk3boot-stage1.efi）：选槽、扣tries、从boot_x的second段加载第二级
│   ├── boot/              # 第二级（gk3boot.efi）：选槽与分派、Linux EFI Stub交接（handoff.{c,h}）、启动菜单（menu.{c,h}、mkfont.py）、
│   │                      #   嵌入执行端（fbimg_blob.S）
│   └── probe/             # gk3probe.efi：硬件探针（BlockIo、GPT、misc、boot_x、Watchdog与ResetSystem、按键与触摸）；除自己的
│                          #   日志外不写盘，但按选项会启动触摸、把gpio174拉低（gk3probe.touchstart）或给设备绑驱动
├── fastbootd/             # gk3-fastbootd：Fastboot协议守护进程与--wipe-data / --clear-bcb / --loader-menu / --clear-oneshot子命令
├── initramfs/             # fastboot.img的构建脚本、PID 1（/init）与辅助工具gk3-fbi
├── test/                  # 单元测试（libgk3core）、AOSP对照测试、gk3-misc测试、fastbootd测试与实机向量
├── qemu/                  # AAVMF + systemd-boot（或Visor）+ NVMe整盘的QEMU端到端测试（测试盘生成、判定脚本、假第二级）
└── scripts/               # 构建镜像、容器与QEMU测试脚本、版本串（version.sh）、上游参考克隆（clone-refs.sh）
```

### 1.3 代码约束（`libgk3core`）

- 纯C11（`-std=c11`），只依赖`<stdint.h>`、`<stddef.h>`、`<stdbool.h>`，可在宿主（glibc/musl/macOS）、UEFI（`-ffreestanding -fno-builtin -mgeneral-regs-only`，EFI侧另有`-mstrict-align`）与Android vendor（`cc_library_static`）之间直接共用。
- 不分配动态内存（不调用`malloc`/`free`），缓冲区由调用方在栈或静态区提供。
- 盘上格式不直接映射C结构体，一律按显式的小端字节序读写（`core/include/gk3core.h`），并在`gk3rec.c`中用`_Static_assert`断言字段偏移与边界。
- 对外的纯函数只接收与输出字节缓冲区，不发起I/O；需要I/O的地方（例如开机菜单读按键、向EC发送命令）由调用方以回调提供。

## 2. ESP布局

### 2.1 本仓库程序使用的文件

| 路径 | 内容 | 写入者 |
|---|---|---|
| `loader/entries/gk3-android.conf` | 唯一的Android条目（§2.2） | 安装器；从旧布局迁移时由OTA postinstall写入 |
| `EFI/gk3boot/gk3boot.efi` | 第一级（§4） | 安装器；ESP上的第一级缺失或第一级ABI较旧（没有标记`gk3boot-stage1 <版本> s1abi=2`，§3.6）时由OTA postinstall写入（先写`.new`、核对后再改名） |
| `EFI/gk3boot/log/boot-N.txt` | 第二级的ESP日志（§5.9） | 第二级 |
| `EFI/gk3recovery/ramdisk.img` | 第三方Recovery的ramdisk（§5.8） | 用户或第三方工具 |

- 外层本身（`EFI/BOOT/BOOTAA64.EFI`、Visor的`EFI/visor/`、systemd-boot的`loader/loader.conf`）由安装器管理。`EFI/Microsoft/**`、用户自己的条目、`EFI/Linux/*.efi`与其他发行版的目录不属于我们，任何组件都不改动。
- 第二级与执行端不在ESP上，而在boot镜像的second段里（§3.6）。`EFI/gk3boot/`下只有第一级`gk3boot.efi`、第二级的日志目录`log/`与gk3probe的目录`probe/`。
- HAL的迁移清理与安装器把`EFI/gk3boot/`下名字合版本串规则（`gk3_s2_ver_ok`，§3.6）、不是`gk3boot.efi`、`log`、`probe`（不分大小写）、不以`.new`结尾、又没有条目引用的子目录当作旧布局的版本目录删除（§2.3）。第三方Recovery因此不放在`EFI/gk3boot/`下。

### 2.2 启动条目

`loader/entries/gk3-android.conf`全文71字节（ASCII、LF、末尾有换行，sha256 `62802245c7d9d221fa8e105b3735c18ba2d5930ddaa9d87c87a1a6103c19646c`）：

```
title      Android
sort-key   0gk3
efi        /EFI/gk3boot/gk3boot.efi
```

- 不写`options`：第二级需要的一切由第一级与第二级自己决定。条目里给出的`options`由第一级去掉它自己的键后转交第二级（§4.3），只用于调试与测试。
- 条目ID：systemd-boot下为`gk3-android.conf`，Visor下为`gk3-android`。第一级、第二级、执行端与HAL都不构造ID、也不拿它和写死的名字比较，需要时一律取外层写入的`LoaderEntrySelected`（例外：从旧布局迁移后的第一次开机，HAL的迁移清理删掉了`LoaderEntrySelected`所指的旧条目时，在`LoaderEntries`里找`gk3-android.conf`或`gk3-android`，之后回到Android改用它，见设备树`boot_control/Bli.cpp`的`BliSelfRemovedIf`）；撤销预置的`LoaderEntryOneShot`之前只拿它与`LoaderEntrySelected`（第二级另与这次写下的值）比较（§5.7），第一级只撤销它在同一次运行里刚写下的值（§4.2第7步）。
- systemd-boot下，没有`LoaderEntryDefault`、`loader.conf`也没有能匹配的`default`行时，默认项是排在最前的条目；`0gk3`排在字母开头的`sort-key`之前，所以默认仍是Android。

### 2.3 从旧布局迁移

旧布局指ROM 1.0.0的ESP：直连条目`<machine-id>-android-{a,b}.conf`与内核副本`/<machine-id>/android/slot_{a,b}/`、`loader.conf`里的`default *-android-<x>.conf`，以及旧版安装器写的救援条目。ROM 1.0.0的HAL部署gk3boot时另有两槽的入口条目`gk3boot-android-{a,b}.conf`（也可能带启动计数`+N`，或是暂存的`.conf.staged`），指向版本目录`EFI/gk3boot/<版本>/`里的`gk3boot.efi`（同一目录另有`fastboot.img`），以及上一版的条目`gk3prev-android-{a,b}.conf`与执行端条目`gk3boot-tools.conf`。

- OTA的postinstall（设备树`bin/gaokun3-ota-postinstall.sh`）在旧布局上先同步目标槽的内核副本，以及直连条目与救援条目的`options`；再写入第一级与`gk3-android.conf`；最后把目标槽的旧入口条目改写成指向第一级：保留`title`、`sort-key`与`options`，去掉启动计数与`version`行，没有时新建一份，并删除它的暂存条目。当前槽的旧入口条目、上一版条目与执行端条目不动：update_engine切槽之前，`loader.conf`的`default`命中的是当前槽的旧入口条目，OTA中断、失败或不切槽时旧ROM照常经它启动。切槽之后开机经第一级从新槽boot镜像的second段加载第二级。
- 旧槽仍是ROM 1.0.0的boot镜像，其中没有第二级：第一级不启动它，选到它时（例如新槽的`tries`用完）把它标为不可启动（§4.2）。
- 新系统经第一级启动、开机完成，且`gk3-android.conf`能经第一级启动Android时，`boot_control` HAL做迁移清理（设备树`boot_control/Gk3Boot.cpp`的`MigrationCleanup`），先把`loader.conf`里我们写的`default *-android-<x>.conf`换成`default gk3-android.conf`并写到盘上；再依次删除旧的入口、暂存、上一版与执行端条目，直连条目（`linux`行被用户改过的保留），救援与recovery条目，内核副本`/<machine-id>/android/`与救援系统`/<machine-id>/rescue/`，以及旧布局的版本目录`EFI/gk3boot/<版本>/`（判据见§2.1），仍被留下的条目引用的目录保留；这些都写到盘上之后，最后删去`default gk3-android.conf`这一行。`default`行不能先删：没有`default`时systemd-boot取排序最前的条目，同一`sort-key`里带`version`行的排在前面，当前槽留着的旧入口条目会排在`gk3-android.conf`之前。每一步都可重入，中途失败时下次开机按ESP的现状继续；清理完成后，指向旧条目的`LoaderEntryDefault`一并删除。
- 安装器按同样的规则清理旧布局。
- 清理完成之前，执行端在`flash:boot_x`之后仍同步该槽直连条目的内核副本（§6.5）。

## 3. 盘上格式

### 3.1 `misc`分区64 KiB布局

| 字节范围 | 大小 | 结构 | 读写方 |
|---|---|---|---|
| `0..2047` | 2 KiB | `bootloader_message`（BCB） | Android `init`/`recovery`、第一级（只读，决定是否扣`tries`）、第二级（动作模式分派）、`gk3-fastbootd` |
| `2048..4095` | 2 KiB | `bootloader_control`（BCAB，前32字节有效） | Android `boot_control` HAL、第一级（扣减`tries_remaining`、标记不可启动）、第二级（动作模式扣减`tries_remaining`、标记不可启动）、`gk3-fastbootd`（`set_active`） |
| `4096..8191` | 4 KiB | 保留 | 不触碰 |
| `8192..10239` | 2 KiB | `gk3_record` v1（GK3私有记录，§3.3） | 第一级（只读`last_slot`）、第二级、`boot_control` HAL、`gk3-fastbootd`、`gk3-misc` |
| `10240..32767` | 22 KiB | 保留 | 不触碰 |
| `32768..65535` | 32 KiB | `MiscVirtualAbMessage`（`@32768`，64字节）等系统区 | Android `libsnapshot`、第一级与第二级（只读）、`gk3-fastbootd`（只读，`snapshot-update cancel`收尾时置`NONE`） |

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

- 停用的字段（flags bit2、`21`、`22`、`360`、`361`、版本块的`389..527`）位置保留、不挪作他用；停用的事件码（10–13、15、16）不再产生，也不复用。第二级写记录之前用`gk3_rec_clear_retired`把停用的字段清零，降级期间旧HAL写入的请求因此作废。
- 记录版本为1，只能向后兼容地扩展：新字段只放在保留区，写者整份原样带过本版不认识的字节。第二级随ROM放在`boot_x`里，刷回旧版boot镜像时，旧版第二级会读写新版留下的记录。
- `gk3_rec_validate`遇到版本号不同的记录判为无效（`GK3_EVERSION`）。这样的记录（以后的格式）不重建、不写：第二级在内存里改用一份空记录（视为已迁移），整次开机都不写回；第一级不读其中的`last_slot`。版本号相同而无效的记录由第二级在动作模式下重建。

### 3.4 第二级版本块（`@8192+384`）

| 偏移 | 大小 | 字段 | 编码与含义 | 写入者 |
|---|---|---|---|---|
| 384 | 4 | `s2_magic` | 小端`0x56334B47`（字节`47 4B 33 56`，`"GK3V"`）；不等于它时整块视为空，`last_slot`按0 | 第二级 |
| 388 | 1 | `s2_layout` | `1`。读者只要求≥1；以后扩展只在本块末尾之后加字段，写者在块已存在时保留原值 | 第二级 |
| 389 | 139 | 停用 | 置零（`gk3_rec_clear_retired`），位置保留、不挪作他用 | 第二级（清零） |
| 528 | 1 | `last_slot` | 第二级最近一次启动Android所用的槽：0=未知，1=`_a`，2=`_b`，其他值按0。BCAB无效时第一级与第二级以它为提示槽 | 第二级 |

`libgk3core`的接口：`gk3_rec_last_slot`/`gk3_rec_set_last_slot`（块为空时写入magic与layout，不封签）。安装器用`gk3_misc_build_install(head, rec, slot)`（与`gk3-misc init --slot <a|b>`相同）一步初始化空BCB、目标槽（`15/6/未成功`，另一槽`0/0`）与带`migrated`标记的记录，不写版本块。

### 3.5 事件码

| 码 | 名字 | slot | aux |
|---|---|---|---|
| 1 | `fallback` | 回落到的槽 | 原来的active槽 |
| 2 | `boot_corrupt` | 损坏或被拒绝的槽 | 第二级发现的内容错误：1头部，2 SHA-1(id)，3内核不是PE，4没有ramdisk，5 FDT无效；第一级拒绝这一槽的原因（§4.2，第二级按`gk3.s1bad`补记）：6 second段里没有可用的第二级（含`boot_x`读不出、镜像头无效），7加载失败，8第二级返回 |
| 3 | `bcb_dropped` | `0xFF` | `gk3_bcb_kind` |
| 4 | `wipe_failed` | `0xFF` | 分派次数 |
| 5 | `refused_merging` | 槽 | VAB状态 |
| 6 | `bootloop` | 槽 | `ok_streak` |
| 7 | `noslot` | `0xFF` | 当时的active槽 |
| 8 | `migrated` | `0xFF` | `dispatch_ver` |
| 9 | `bcb_ignored` | `0xFF` | `gk3_bcb_kind` |
| 10–13 | `default_reset`、`intent_dropped`、`to_windows`、`default_set` | | 停用：不再产生，名字保留，便于查看旧事件 |
| 14 | `recovery_loop` | 槽 | `gk3_bcb_kind` |
| 15–16 | `s2_trial_failed`、`s2_fallback` | | 停用：不再产生，名字保留，便于查看旧事件 |

第一级不写GK3记录：它拒绝并标为不可启动的槽经`gk3.s1bad`交给第二级（§4.3），由第二级在这次开机写记录时补记`boot_corrupt`。

### 3.6 boot镜像的second段与两级的标记

第二级`gk3boot.efi`放在boot镜像（头版本2）的second段里，`boot_a`、`boot_b`各一份。second段在ramdisk段之后（按页对齐），头部的SHA-1(id)按mkbootimg的规则把它算在内（§5.4第1步）。ROM构建时由构建系统以`mkbootimg --second`放入（§7）。

- **第二级的标记**：二进制里有ASCII串`gk3boot-second s1abi=2 <版本>`（`GK3_S2_MARKER`后接版本串与NUL）。第一级用`gk3_s2img_check`判断second段是不是第二级：`MZ`头、`e_lfanew`处的`PE\0\0`、machine `0xAA64`、可选头magic `0x20B`（PE32+）、subsystem 10（EFI application），且含这个标记，其后是合规的版本串、以NUL结尾。都满足才加载；second段为空或超过`GK3_S2IMG_MAX`（16 MiB）时同样视为没有第二级。标记写明第二级认得的第一级ABI：第一级只加载`s1abi=2`的第二级。
- **第一级的标记**：`gk3boot-stage1 <版本> s1abi=2`。OTA postinstall据此判断ESP上的第一级要不要换，安装器与ROM构建据此确认文件是这一版的第一级。
- **执行端**：`fastboot.img`在构建时嵌进第二级的PE（§8.4），second段里只有第二级这一个文件；执行端与第二级同一版本，一起走A/B。
- **版本串**（`gk3_s2_ver_ok`）：1–63个字符，只含`[A-Za-z0-9._+-]`，不等于`.`与`..`。

## 4. 第一级（`gk3boot-stage1.efi`）

### 4.1 职责与禁止事项

第一级只做四件事：读`misc`并按GBL的规则选槽、为未确认的槽扣一次`tries`、读这一槽`boot_x`的second段并确认是第二级、用`LoadImage`/`StartImage`从内存把控制交给第二级（§4.2）。

- 不显示菜单、不画图、不读按键；ConOut只在终止路径（§4.4）输出ASCII文字。
- 不写ESP、GK3记录与BCB。写入只限三处：BCAB（扣`tries`及还回、标记不可启动）、`LoaderEntryOneShot`（§4.2第5、7步），以及终止路径里的`LoaderConfigTimeoutOneShot`。
- 任何情况下都不返回外层：这一槽的第二级加载失败或返回时把这一槽标为不可启动、重新选槽；没有可用的第二级，或失败与槽无关时，走终止路径。
- 正常开机（选中的槽已标成功）的I/O：GPT、`misc`前64 KiB、`boot_x`的头与second段各读一次，不写。PE不超过64 KiB（`efi/Makefile`的`check`断言），二进制里有ASCII标记`gk3boot-stage1 <版本> s1abi=2`（§3.6）。

### 4.2 选槽与加载第二级

流程在`efi/stage1/stage1.c`，规则用`libgk3core`的纯函数（`gk3_s1_select`、`gk3_s2img_check`、`gk3_s1_loadopts`，主机单测）：

1. 从自己所在的盘读GPT，确认自己在这块盘的ESP上，定位`misc`（找盘的规则与第二级共用，`efi/lib/gk3disk.c`），读`misc`前64 KiB：BCB、BCAB、GK3记录与VAB。任何一步失败都走终止路径。
2. 提示槽：`gk3.hint`给出时用它；否则取有效记录里的`last_slot`；都没有就是`_a`。规则与第二级相同（§5.2第1条）。
3. 是否扣`tries`：只在BCB为空、条目没有`gk3.action`/`gk3.initrd`/`gk3.slot`、不是观察模式（`gk3.observe=1`）时扣。进recovery、执行端的那一次不扣；这几种之后又改为启动Android的，由第二级扣（§5.2第3条）。第一级读这几个键时，制表符与空格同样是分隔符（`gk3_s1_opts_ascii`），与转交给第二级时的分词相同（§4.3），两级看到同样的键。
4. 选槽（`gk3_s1_select`，即不改BCAB的`gk3_select_slot`），读选中槽`boot_x`的头与second段，用`gk3_s2img_check`确认是第二级（§3.6）。按选槽结果的种类：
   - `boot`（选出了可启动的槽）：这一槽没有可用的第二级（second段为空或不是第二级，也包括`boot_x`分区缺失、读取出错、镜像头无效）时，在BCAB里把它标为不可启动（`SetSlotAsUnbootable`，原因6），重新选槽。
   - `bcab_invalid`：不写BCAB。加载提示槽的第二级，不行时加载另一槽的，并改为启动另一槽。
   - `noslot`、`merging`：不扣、不标，只为进执行端加载第二级：先加载选出的槽（active槽）的，不行时加载另一槽的。
   - `forced`（条目带`gk3.slot`，测试用）：只加载这一槽的第二级，不扣、不标。

   两槽都没有可用的第二级（`forced`时是这一槽没有）时走终止路径。
5. 种类为`boot`、按第3步要扣、且这一槽未标成功时扣一次（`gk3_bcab_mark_attempt`）。BCAB改过（扣过`tries`或标过不可启动）就写回`misc`并读回核对；写不进去时这一次不算扣过（`gk3.s1tried=0`），交给第二级（第二级会再试着写，写不进去时fail-open）。扣过时再把`LoaderEntryOneShot`预置为`LoaderEntrySelected`（条件与第二级相同，§5.7）：新槽的第二级开机即卡死、被看门狗复位时，外层仍回到这个条目继续扣（§4.5）。
6. 从内存`LoadImage`：SourceBuffer为second段，设备路径为ESP上的虚拟路径`\EFI\gk3boot\boot_<x>`（`<x>`是读取second段的那一槽，ESP上并没有这个文件），第二级的`DeviceHandle`因此是ESP，它据此找盘、写ESP日志。然后写LoadOptions（§4.3），把看门狗设为120秒（代码`0x10003`，第二级早期卡死时由固件复位），`StartImage`。
7. 加载失败或第二级返回：先删除第5步预置的`LoaderEntryOneShot`（之后选出的槽不扣`tries`时，第二级不知道有它）；种类为`boot`时把这一槽标为不可启动（原因7加载失败，8返回），回到第4步；其他种类走终止路径。失败与这一槽无关时（条目的`options`太长、交给第二级的LoadOptions放不下，做不出设备路径，取不到第二级的`LoadedImage`），换哪一槽结果都一样：不标记任何一槽，第5步为这一槽扣过的那一次还回去（`gk3_bcab_refund_attempt`），走终止路径。

一次开机最多试8轮。第一级拒绝并标为不可启动的槽与原因经`gk3.s1bad`交给第二级，由第二级记进GK3记录（事件`boot_corrupt`，§3.5）。

### 4.3 交给第二级的LoadOptions（第一级ABI 2）

第一级把外层传来的LoadOptions去掉以`gk3.s1`开头的词（第一级自己的键）以及以`gk3.ver=`、`gk3.trial=`开头的词（第一级ABI 1的键），其余的词按原顺序、以一个空格相连转交，再追加（`gk3_s1_loadopts`）：

| 键 | 值 | 含义与第二级的用法 |
|---|---|---|
| `gk3.s1` | 第一级的版本串 | 存在即"经第一级启动"；传给Android `androidboot.gk3boot.s1` |
| `gk3.s1abi` | `2` | 第一级ABI |
| `gk3.s1slot` | `a` / `b` | 第一级的选槽结果：要启动的槽。种类为`boot`、`bcab_invalid`、`forced`时，第二级就来自这一槽的second段；为`noslot`、`merging`时可能来自另一槽 |
| `gk3.s1sel` | `boot` / `bcab_invalid` / `noslot` / `merging` / `forced` | 选槽结果的种类（`gk3_s1sel`）；第二级以它与`gk3.s1slot`为准，不自己选槽（§5.2第2条） |
| `gk3.s1tried` | `0` / `1` | `1`=第一级已为`gk3.s1slot`扣过一次`tries`、写回BCAB并预置了`LoaderEntryOneShot`，第二级不重复扣、不重复预置；只能与`boot`同时出现 |
| `gk3.s1bad` | 如`b6`、`a6,b8` | 可选：这次被第一级拒绝并标为不可启动的槽与原因（`GK3_BOOTC_*`的6–8，最多4项）；第二级逐项记`boot_corrupt`事件（§3.5） |

第二级用`gk3_s1_parse`读这些键：没有`gk3.s1`时按"不经第一级"处理；`gk3.s1abi`不是`2`，或任一键缺失、不合规时记异常日志，同样按"不经第一级"处理（自己选槽、扣`tries`），不fail-open。第一级只加载标记为`s1abi=2`的第二级（§3.6）。

### 4.4 终止路径

没有可用的第二级时（两槽都试过，或`gk3.slot`指定的那一槽不行），以及第一级自己出错或遇到与槽无关的失败时（分配内存、读GPT或`misc`失败、条目的`options`太长等），第一级在ConOut上输出`gk3boot: no usable gk3boot second stage in boot_a or boot_b`，其后逐行列出第一级自己的错误与每一次尝试的槽和原因。还没有写回的BCAB改动（不可启动标记、还回的`tries`）先写回（写不进去时另起一行说明）。第一级不写ESP日志，屏幕是唯一的诊断。然后：

- 外层的`LoaderFeatures`有bit1（`CONFIG_TIMEOUT_ONE_SHOT`）时写`LoaderConfigTimeoutOneShot=menu-force`（属性`NV|BS|RT`，读回核对），10秒后冷复位：外层显示菜单、不倒计时，用户可以进入其他系统或安装器。
- 否则（没有bit1，或写入、读回失败）关闭看门狗，60秒后关机。变量没有写好时不复位：复位后外层会按默认项再次启动第一级。

两种结局本身都不复位进入循环，但第一级不停止固件的EC开机看门狗（§5.5）：没人操作时它约60秒后先到，平板关机再开机。外层不倒计时的菜单把它送来的电源键当作确认、启动默认项，60秒后关机的一支也被它抢先；外层的默认项仍是第一级时，平板因此每约一分钟重启一次，直到有人操作。这一情形只在第一级走终止路径时出现。

### 4.5 A/B回退与第二级的更新

第二级随boot镜像由update_engine写进目标槽，与同一镜像里的内核出自同一次ROM构建。OTA不在ESP上写第二级；postinstall只在ESP上的第一级缺失或第一级ABI较旧时写入第一级（§2.1）。

- OTA把新槽设为active（`15/6/未成功`）。第一级每次开机先为它扣一次`tries`、写回BCAB并预置`LoaderEntryOneShot`，再加载它的第二级。新槽的第二级卡死、被看门狗复位，或新ROM没有开机完成就重启时，外层经`LoaderEntryOneShot`回到`gk3-android.conf`（默认项是别的系统时也是如此），第一级继续扣；`tries`用完后`gk3_select_slot`回落到旧槽，加载的也是旧槽的第二级。
- 新槽的第二级加载失败或返回时，第一级在同一次开机内把新槽标为不可启动、改选旧槽（§4.2第7步）。
- 开机完成时Android把新槽标记为成功（`markBootSuccessful`），HAL删除为这次验证预置的`LoaderEntryOneShot`（§5.7）。
- BCB不为空的那一次（进recovery、执行端）第一级不扣`tries`；之后仍启动Android的由第二级扣（§5.2第3条）。
- 一个槽的boot镜像里没有可用的第二级（例如刷入了不带second段的boot镜像，或是ROM 1.0.0的boot镜像）时，第一级拒绝启动这一槽，把它标为不可启动（§4.2第4步）。

## 5. 第二级（`gk3boot.efi`）

第二级放在boot镜像的second段里（§3.6），由第一级从内存加载。不经第一级直接启动它时（例如开发时）也能运行，这时它自己选槽、扣`tries`（§5.2）。

### 5.1 选项（LoadOptions）

以空格分隔的键值，未识别的键忽略；值不合法时fail-open（§5.6）。经第一级启动时，条目的`options`由第一级去掉它自己的键后转交（§4.3）。

| 选项 | 取值 | 说明 |
|---|---|---|
| `gk3.s1`、`gk3.s1abi`、`gk3.s1slot`、`gk3.s1sel`、`gk3.s1tried`、`gk3.s1bad` | 见§4.3 | 第一级交来的键。不合规时记异常日志、按不经第一级处理，不fail-open |
| `gk3.observe` | `0` / `1` | `1`=观察模式：决策照算，"会怎么做"只记日志；不写`misc`、不扣`tries`、不消费BCB，每次开机写一份ESP日志；第一级也不扣`tries`。`0`或不给=动作模式 |
| `gk3.dispatch` | `0` / `1` | BCB分派与异常进执行端的开关，缺省`1`（编译期`DISPATCH_DEFAULT`）；`0`只用于调试 |
| `gk3.slot` | `a` / `b` | 强制启动这一槽（调试用）；第一级只加载这一槽的第二级（`gk3.s1sel=forced`）；动作模式下不扣`tries`、不跳转`noslot`/`merging`/`bootloop`，仍更新GK3记录并写ESP日志 |
| `gk3.hint` | `a` / `b` | BCAB无效时启动的槽；缺省取记录里的`last_slot`，再没有就是`_a`。第一级用同样的规则 |
| `gk3.action` | `fastboot` / `menu` | 直接进执行端（`why=fastboot`/`menu`），不看分派开关、不碰BCB；执行端不可用时fail-open；带它的条目是专用条目（§5.7） |
| `gk3.fbtcp` | `0` / `1` | 原样传给执行端，打开TCP 5554（开发用，不认证） |
| `gk3.initrd` | ESP上的路径 | 第三方Recovery：用这一份initrd、`boot_x`的内核启动（§5.8），带它的条目是专用条目；与`gk3.action`同时给出时判非法 |
| `gk3.touchmap` | `0`–`7` | 启动菜单的触摸坐标映射，缺省`0` |
| `gk3.menudebug` | `0` / `1` | 启动菜单底部显示触摸原始坐标（校准`touchmap`用） |
| `gk3.menupick` | `android` / `recovery` / `fastboot` / `fox` / `other` / `poweroff` | 本次运行中第一次要显示的菜单（按键调出的菜单或fail-open菜单）不画，当作选了这一项；给出时视为按键触发（QEMU测试用：QEMU里没有PMIC） |

### 5.2 选槽与BCB分派

1. **提示槽**：`gk3.hint`给出时用它；否则取记录里的`last_slot`（第二级每次启动Android时写入）；都没有就是`_a`。第一级用同样的规则。
2. **选槽**：
   - 经第一级（`s1_selection`）：用第一级交来的`gk3.s1slot`与`gk3.s1sel`，不调用`gk3_select_slot`（第一级扣过`tries`之后再选，`tries`扣到0的槽会被换掉）；active槽与是否回落仍按BCAB算。BCAB无效时启动`gk3.s1slot`，即第一级加载第二级的那一槽；`gk3.s1sel=boot`而第二级读到的BCAB无效时同样按BCAB无效处理。
   - 不经第一级（`gk3_select_slot`，第一级用的也是它）：
     - BCAB的CRC或头字段无效：启动提示槽，不写BCAB，记`event=bcab_invalid`（HAL随后重建BCAB）。
     - BCAB有效：选`priority`最高的可启动槽（平手取`_a`）。最高优先级的槽不可启动而另一槽可启动时：VAB `merge_status == MERGING`则拒绝回落（`GK3_SEL_MERGING`），否则回落到另一槽，记`event=fallback`。两槽都不可启动：`GK3_SEL_NOSLOT`。
3. **扣减`tries_remaining`**：选中的槽`successful_boot == 0 && tries_remaining > 0`时减1（`gk3_bcab_mark_attempt`）。经第一级且`gk3.s1tried=1`时第一级已经扣过、写回了BCAB，第二级不重复扣，也不写BCAB（按键菜单里选了启动Android以外的项时除外，见§5.5）；`gk3.s1tried=0`而这一次仍启动Android时（例如BCB被清掉之后）由第二级扣。动作模式下重算CRC32写回BCAB并读回核对，写不进去就fail-open。进recovery、执行端的那一次不扣`tries`。已标成功的槽BCAB逐字节不动。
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
5. **进执行端的其他情形**：两槽都不可启动（`why=noslot`）、合并中不许换槽（`why=merging`）、已确认的槽连续`GK3_BOOTLOOP_THRESHOLD`次没有开机完成（`why=bootloop`）。执行端不可用（第二级构建时没有嵌入`fastboot.img`，或两槽的内核都读不出）时记日志、照常启动Android，不消费BCB；`noslot`、`merging`时Android也无法启动，fail-open。用户自己选的执行端（启动菜单的刷机模式、`gk3.action`专用条目）不可用时同样fail-open，不改启动Android；BCB与`bootloop`不在此列：BCB不消费，fail-open会在每次开机重现。进执行端的那一次不扣`tries`、不加`boot_streak`。
6. **`boot_x`是否带recovery（`gk3_ramdisk_scan`）**：ROM以`BOARD_USES_RECOVERY_AS_BOOT`构建时，`boot_x`的ramdisk就是recovery的ramdisk，正常启动用的文件位于其中的`first_stage_ramdisk/`。first stage init只在cmdline带`androidboot.force_normal_boot=1`时切入该目录启动Android，否则进入recovery；旧结构的ramdisk没有这个目录，带上该参数反而无法启动。按AOSP的约定，`boot_x`自身的cmdline不含这个参数，由引导程序决定是否添加。第二级因此解压ramdisk、查看文件名：
   - 正常启动只看`first_stage_ramdisk/`，有则追加该参数（与first stage init的判据相同）。
   - recovery类请求还要求根目录下有`system/bin/recovery`，两者都有才交给recovery，否则照旧进执行端。
   - 直连条目不经过第二级，写这些条目的程序按同一判据（同一个`gk3_ramdisk_scan`）在`options`里加上该参数：执行端`flash:boot_x`后的ESP同步（§6.5）与OTA postinstall在旧布局上的同步（§2.3）。
   - 支持gzip（缺省）、lz4 legacy（`BOARD_RAMDISK_USE_LZ4`）与不压缩的newc cpio；多个gzip成员、多份cpio首尾相接时按内核解initramfs的方式依次读取。修改ramdisk的压缩方式之前须先让第二级支持新格式，否则会按旧结构处理：正常启动不加该参数，启动后进入的是recovery。
   - 解压使用64 KiB环形窗口，要找的文件名都已见到即停止；不核对gzip的CRC32（整份`boot_x`已核对过SHA-1）。mkbootfs按名字排序写入条目，`first_stage_ramdisk/`排在前面，正常启动只需解压几KB。
7. **动作模式的GK3记录**：`boot_streak +1`（开机完成由HAL清零），回落、BCB等事件追加进事件环，`gk3.s1bad`的每一项补记`boot_corrupt`，写入`last_slot`，清零停用字段，本版不认识的字节原样带过；写后读回，写不进去只记日志、照常启动（记录是参考信息）。记录的版本号不是1时不重建、不写（§3.3）。不启动Android的出口（第三方Recovery条目，按键菜单里的恢复模式、第三方Recovery、其他系统与关机，以及fail-open，§5.6）不写记录；`gk3.s1bad`有项而这次运行还没写过记录时例外，写一次记下这几条事件，`boot_streak`与分派计数不动：BCAB里的标记是持久的，第一级下一次不会再报这一槽。刚写`misc`失败而fail-open时不再写。

### 5.3 `boot_x`损坏时换槽

动作模式、未强制槽、不是第三方Recovery、选槽结果为正常启动时，第二级在写BCAB之前读入整份`boot_x`、校验SHA-1(id)并检查内核、ramdisk与dtb，错误分两类：

- **内容错误**（头解析失败、头版本不是2、`total_size`不合理、SHA-1(id)不符、内核不是PE、没有ramdisk、FDT无效）：记`boot_corrupt`事件，在BCAB里把该槽标为不可启动（`SetSlotAsUnbootable`），即使没有扣`tries`也写BCAB。
  - 经第一级：第二级就来自这一槽，不在这里换槽。BCAB写回并读回核对之后（写不进去就fail-open）写GK3记录，预置`LoaderEntryOneShot`（§5.7）后冷复位，由第一级重新选槽、加载另一槽自己的第二级。这次开机外层读到`LoaderEntryOneShot`时已经删除了它（这次可能就是按它进来的），不再预置的话，复位后外层启动自己的默认项；默认项是别的系统时，Android要等用户手动选择。
  - 不经第一级：重新选槽（可能得到另一槽、`noslot`或`merging`）。另一槽也是内容错误时同样标记，结果为`noslot`。
- **读取错误**（GPT里没有`boot_x`、分配内存失败、I/O错误）：可能只是这一次的故障，不写BCAB、不换槽，fail-open。标记是持久的，误标会把完好的槽永久换成另一槽，而另一槽可能是更旧的Android。

观察模式只记"会怎么做"。

### 5.4 交接与cmdline

1. **读取并校验`boot_x`**：从唯一定位的目标盘读取`boot_a`或`boot_b`，校验Android Boot Image Header v2，提取kernel、ramdisk、dtb，并按AOSP `mkbootimg`的规则对5个分段（`kernel`、`ramdisk`、`second`、v1起的`recovery_dtbo`、v2的`dtb`）逐段哈希`data || le32(size)`，计算SHA-1并与头部的`id[0..19]`比对。
2. **安装DTB与initrd**：dtb拷贝至`EfiACPIReclaimMemory`并以`InstallConfigurationTable(&EfiDtbTableGuid, ...)`注册；在新句柄上安装`EFI_DEVICE_PATH_PROTOCOL`（`LINUX_EFI_INITRD_MEDIA_GUID`）与`EFI_LOAD_FILE2_PROTOCOL`，由内核EFI Stub回调读取initrd（启动Android时为`boot_x`的ramdisk，进执行端时为嵌在第二级里的`fastboot.img`，第三方Recovery时为ESP上的那一份）。
3. **拼接cmdline**：
   - Android（`gk3_cmdline_android`）：以`boot_x`内置的cmdline为底，去掉冲突的键后追加`androidboot.slot_suffix=_<a|b> androidboot.bootloader=gk3boot-<版本> androidboot.gk3boot.event=<...> [androidboot.gk3boot.s1=<第一级版本>] androidboot.gk3boot.mode=<observe|action> [androidboot.gk3boot.streak=<N>] [androidboot.gk3boot.dispatch=1] [androidboot.gk3boot.executor=1] [androidboot.serialno=<整机序列号>] [androidboot.force_normal_boot=1] [drm_client_lib.active= quiet]`。`s1`只在经第一级启动时出现；`executor`只在这个第二级带执行端时出现，HAL据此与`dispatch`判断执行端是否可用。`boot_x`内置cmdline里的`androidboot.force_normal_boot`总是去掉，只在`boot_x`带recovery且不是进入recovery时追加（§5.2第6条）。`drm_client_lib.active=`（值留空）与`quiet`只在正常启动Android时追加，`boot_x`内置cmdline里已有的键照它的（§5.10）。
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
| 刷机模式 / Fastboot | 第二级带执行端（构建时嵌入了`fastboot.img`），且至少一个槽的`boot_x`可用 | `why=fastboot`进执行端；嵌入的`fastboot.img`不是gzip或两槽的内核都读不出时fail-open（§5.6） |
| 第三方 Recovery / Third-party recovery | `EFI/gk3recovery/ramdisk.img`存在，且选中槽的`boot_x`可用 | 等同`gk3.initrd=EFI/gk3recovery/ramdisk.img`（§5.8） |
| 其他系统 / Other systems | 外层的`LoaderFeatures`有bit1（`CONFIG_TIMEOUT_ONE_SHOT`） | 写`LoaderConfigTimeoutOneShot=menu-force`（`NV|BS|RT`，UCS-2加结尾NUL，写后读回）后冷复位，外层显示菜单、不倒计时（EC开机看门狗仍在开机约60秒时到期，§5.5：外层为systemd-boot时总是如此，为Visor时只在无人操作时）；写不进去时留在菜单里，上方显示"无法设置启动管理器变量" |
| 关机 / Power off | 总是 | 这次运行预置过`LoaderEntryOneShot`且它仍是写下的值时先删除（§5.7），然后`ResetSystem(EfiResetShutdown)` |

**`tries`**：除"启动 Android"外，菜单里的项都不扣`tries`。第一级已为选中的槽扣过（`gk3.s1tried=1`）而选了这些项时（包括300秒无输入关机），第二级在交接、冷复位或关机之前把这一次还回去：`tries`加1（`gk3_bcab_refund_attempt`），写回BCAB并读回核对，ESP日志里留一行；写不进去时记异常日志、照常往下走，这一次仍算扣过。`LoaderEntryOneShot`照§5.7处理：交接之前照常预置，关机之前撤销。

**输入**：画出菜单后关闭看门狗；等三个键全部松开（最多10秒），清空ConIn，读一次触摸状态作为基准，然后才接受音量键、电源键、回车、空格与触摸。连续300秒没有输入时清屏并关机（不是冷复位）。没有GOP时按键调出的菜单直接启动Android。菜单上的中文必须写在`efi/boot/menu.c`的字符串里：`mkfont.py`只从这个文件挑选字形。

**EC开机看门狗**：固件每次开机以60秒武装EC的开机看门狗（EC命令0x55），从内部存储启动时只在`ExitBootServices`时停止；到期后平板先收到一次电源键事件（扫描码0x0102，菜单把它当作确认），随后关机再开机（推断是EC按住了电源键，直到PMIC的长按关机）。按键调出的菜单与fail-open菜单（§5.6）都是等人处理的状态，画出后就停止它，之后不再武装：菜单可以一直等，没人操作时由300秒无输入关机收尾。fail-open菜单不停止的话，那次电源键会选中"启动 Android"冷复位重试，没人操作时每约一分钟重启一次。停止命令经高通I2C协议的实例16发给EC（`efi/lib/gk3ecwdt.c`；帧、回包校验与重试在`core/src/ecwdt.c`），每次开机只发一次，只在有华为触摸启动协议的固件上发送；发送失败只记日志，此时菜单仍会在开机约60秒时（从固件武装起算）被打断。

### 5.6 fail-open

可恢复的处理（换槽、进执行端）都做过之后仍无法启动Android时（执行端不可用、`boot_x`都已损坏或无法读取、交接返回、选项不合法、未找到盘等），第二级：

1. 记日志并写入ESP（§5.9）；第一级拒绝的槽（`gk3.s1bad`）还没记进GK3记录时写一次（§5.2第7条）。
2. 打开屏幕输出（动作模式平时不在屏幕上输出文字），在ConOut上显示原因。
3. 有GOP时显示fail-open菜单：上方为标题"无法启动 Android / Android cannot be started"与原因（ASCII，按屏宽折行，最多4行），下方为§5.5中当时可用的项。"启动 Android"在这里表示重试：预置`LoaderEntryOneShot`（§5.7）后冷复位。选恢复模式、刷机模式、第三方Recovery后若再次失败，回到本菜单并换成新的原因。输入与300秒无输入关机同§5.5。
4. 没有GOP时原因已在ConOut上，关闭看门狗与EC开机看门狗（§5.5），60秒后关机。

除了用户选择的项，fail-open不冷复位、不返回外层（返回或复位都会让外层再次启动我们，无人值守时形成重启循环），也不把`LoaderEntryOneShot`写成别的条目。观察模式同样写日志、显示菜单，但不写`misc`；用户选的项要写变量时照常写。

### 5.7 预置`LoaderEntryOneShot`

交给`boot_x`里的recovery、执行端、第三方Recovery之前，fail-open菜单里"启动 Android"冷复位之前，经第一级时发现`boot_x`内容损坏、标为不可启动后冷复位之前（§5.3），以及动作模式下还在验证的开机（第二级这次扣了选中槽的`tries`，即新槽还没有标记成功；写完BCAB就写），第二级把`LoaderEntryOneShot`写成外层这次开机写下的`LoaderEntrySelected`（属性`NV|BS|RT`，写后读回），从那里重启（例如恢复出厂设置之后）或中途崩溃仍回到这个条目，不会进入外层的默认项。外层读到`LoaderEntryOneShot`就删除它，所以每次开机都要写；同一次运行里已经写过、值还在时不再写。

第一级扣了`tries`时由第一级在加载第二级之前预置（§4.2第5步）。第二级收到`gk3.s1tried=1`时不重复写；值仍等于`LoaderEntrySelected`时把它当作这次运行写下的值（`adopt_s1_oneshot`），关机时照样撤销。接手在检查其他选项之前：第一级把不合法的值（如`gk3.observe=2`）当作没给、照常扣`tries`并预置，第二级随后因这个值fail-open，在fail-open菜单里关机时同样撤销。

不写的情况（只记日志）：外层的`LoaderFeatures`没有bit3（`ENTRY_ONESHOT`）；没有`LoaderEntrySelected`或它不是ASCII；条目是专用条目（带`gk3.action`或`gk3.initrd`）：它的ID就是专用条目自己，从执行端重启会再次进入执行端。写不进去时记异常日志，照常交接。已经验证过的正常启动不预置：Android里的普通重启进外层的默认项，只有必须交给gk3boot的重启（misc里有待执行的BCB、新槽验证中、OTA装好等着启动）由HAL在关机钩子里写；还在验证的开机预置的值由HAL在开机完成时删除（值仍等于`LoaderEntrySelected`、且下一次重启不必交给gk3boot时；与关机钩子在misc的`flock`下串行），所以开机过程中崩溃时外层回到这里扣次数、回落，开机完成之后的重启照常进外层的默认项。在启动菜单或fail-open菜单里关机时，撤销这次运行写下的值。

关机时撤销：不撤销的话，下一次按电源键外层直接启动这个条目，而不是它的默认项。`LoaderEntryOneShot`仍等于`LoaderEntrySelected`时删除它，否则不动。

- 在执行端里关机（主菜单的Power off、Fastboot的`shutdown`（`powerdown`）命令、空闲关机）之前，`/init`在后台运行`gk3-fastbootd --clear-oneshot`，两者的数据逐字节相同时删除。子命令开头调用`alarm(5)`，5秒内没有结束时由`SIGALRM`结束，`/init`记下退出码142。`SIGALRM`只在进程处于可中断的等待中（例如等待efivarfs的锁）或返回用户态时生效：uefisecapp的调用本身卡住时，进程处于不可中断的等待中，`SIGALRM`无法结束它；调用较慢、超过5秒才完成时，进程在系统调用返回时才结束，这时`LoaderEntryOneShot`可能已删除。所以`/init`最多等6秒，到时不论结果都执行`poweroff -f`，没等到时记一行日志。`efivarfs`没有挂载时不检查，只记一行日志。
- 第二级预置（或接手第一级预置的值）之后交接失败、在fail-open菜单里关机（选择关机、300秒无输入、没有GOP时60秒后）之前，第二级自己删除这次写下的值；它已被改写时不动，删除失败时记异常日志，照常关机。
- 第一级为一槽预置之后，这一槽的第二级加载失败或返回时，第一级在重新选槽之前删除它（§4.2第7步）。
- 冷复位之前不撤销（fail-open菜单的"启动 Android"与"其他系统"、`boot_x`内容损坏标为不可启动后）：复位后外层读到它就删除，重试与第一级重新选槽要回到的正是这个条目。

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

`fastboot.img`嵌在第二级里（§3.6），由第二级搭配`boot_x`中的Android内核拉起，分两层：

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
| `boot_control` HAL扩展 | `device/huawei/gaokun3/boot_control/` | 开机完成后清零`boot_streak`、取出未通知的事件；经第一级启动时完成从旧布局迁移后的清理（§2.3）；开机完成时删除第一级或第二级为还在验证的开机预置的`LoaderEntryOneShot`，必须交给gk3boot的重启（BCB待执行、新槽验证中或等着启动）在关机钩子里写它；按`androidboot.gk3boot.dispatch`与`executor`导出执行端是否可用；导出外层的条目与默认项，处理系统设置发来的"重启到引导菜单"、"重启到指定的系统"与"默认系统"请求 |
| OTA postinstall | `device/huawei/gaokun3/bin/gaokun3-ota-postinstall.sh` | ESP上的第一级缺失或第一级ABI较旧时写入ROM自带的第一级（§2.1）；旧布局上另同步目标槽的内核副本与直连条目，写`gk3-android.conf`并改写旧入口条目（§2.3）。第二级随boot镜像由update_engine写入，postinstall不处理 |
| ROM构建 | `device/huawei/gaokun3/`（`BoardConfig.mk`、`device.mk`、`prebuilt-gk3boot/`） | `TARGET_BOOTLOADER_IS_2ND := true`，第二级复制为`$(PRODUCT_OUT)/2ndbootloader`，由构建系统以`mkbootimg --second`放进boot镜像；`BOARD_PREBUILT_BOOTLOADER`为第一级，第一级另装进`/vendor/boot/gk3boot/`供postinstall写入ESP |
| 安装器 | [installer](https://github.com/gaokun3-dev/installer) | 写入外层、第一级与单一条目，用`gk3_misc_build_install`初始化`misc`；旧布局按§2.3的规则清理 |

HAL经已挂载的`efivarfs`读写BLI变量；ROM里的`ro.boot.gk3boot.*`来自第二级追加的`androidboot.gk3boot.*`（§5.4）。

## 8. 构建与测试

### 8.1 宿主单元测试

```bash
# 编译libgk3core、gk3-misc与fastbootd并运行全部宿主测试（libgk3core 873条断言，含按键判定、两级加载与EC开机看门狗）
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

# 第一级与第二级：QEMU端到端（缺省50个场景；GK3_BOOTIMG给出实机镜像时另有real，GK3_VISOR_EFI给出Visor时另有visor-*，
# build/里已有fastboot.img与测试内核时另有exec-*）
bash scripts/test-boot.sh

# gk3-fastbootd：协议、白名单、sparse、LP、VAB守卫、ESP与子命令（静态版、ASan/UBSan版各311项）
bash scripts/test-fastbootd.sh

# fastboot.img：QEMU下的11个界面、USB枚举与按键场景
bash scripts/test-initramfs.sh

# 第二级 + fastboot.img + gk3-fastbootd的端到端场景（exec-*），all为test-boot.sh的全部场景加exec-*
bash scripts/test-executor.sh all
```

- QEMU场景的测试盘由`qemu/fixture.py`生成。ESP为`--layout s1`：外层systemd-boot（`timeout 0`）、第一级与`gk3-android.conf`，场景给出第二级选项时另有排在最前的测试条目`gk3-s1test.conf`。第二级不在ESP上：`boot_a`、`boot_b`镜像（头版本2）的second段里各放一份本次构建的`gk3boot.efi`（`mkdisk --second-a`/`--second-b`）；也可以是空的，或是`qemu/fake-s2.c`编出的带标记的假第二级（打印、返回、复位三种）；`second-set`在两次开机之间换掉一槽的second段。用到执行端的场景另编一份嵌入执行端的第二级（`make -C efi B=… FASTBOOT_IMG=…`）放进second段。场景列表与各自的判据见`qemu/run-boot-tests.sh`的开头，分为观察模式、动作模式与BCB分派、`boot_x`损坏、recovery放在boot里、执行端（`exec-*`）、启动菜单与fail-open、两级加载（`s1-*`）、外层换成Visor（`visor-*`）几组。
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

版本串由`scripts/version.sh`给出：HEAD正好是发布tag `vX.Y.Z`（预发布为`vX.Y.Z-rc.N`）时为`X.Y.Z`，其后的提交为`git describe`的形式（如`0.4.0-3-g0123456789ab`），工作树有未提交的改动时加`.dirty`。第一级与第二级的版本串相同（同一提交构建），进入`androidboot.bootloader=gk3boot-<版本>`与两级的标记（第一级`gk3boot-stage1 <版本> s1abi=2`、第二级`gk3boot-second s1abi=2 <版本>`，§3.6）；`efi/Makefile`在构建时按`gk3_s2_ver_ok`的规则检查版本串。

本版的接口：第二级放在boot镜像的second段（§3.6），第一级ABI 2（§4.3），GK3记录v1与版本块layout 1（§3.3、§3.4）。另有单一条目、启动菜单、`boot_x`损坏时换槽与执行端的Other systems；Windows等其他系统由外层启动。

`make -C efi FASTBOOT_IMG=<路径>`把执行端嵌进第二级（`efi/boot/fbimg_blob.S`以`.incbin`放进只读数据段）：文件必须是gzip、不超过4 MiB，路径或内容变了就重新嵌入。不给时第二级不带执行端（§5.2第5条）；`scripts/test-boot.sh`的缺省构建即如此。

`scripts/build-prebuilt.sh <输出目录>`先运行主机单测，再编出执行端`fastboot.img`（`scripts/build-fastboot-img.sh`），然后用与测试相同的arm64构建镜像编出嵌入这份`fastboot.img`的`gk3boot.efi`与`gk3boot-stage1.efi`，写入`version`，并核对第二级嵌入的正是这次编出的`fastboot.img`，以及两个EFI程序里的标记与版本串（输出目录里只有`gk3boot.efi`、`gk3boot-stage1.efi`与`version`，`fastboot.img`留在`build/fastboot/`）：

- 工作树有未提交的改动时拒绝构建；构建镜像固定了编译器、binutils等包的版本，同一提交的产物逐字节相同。
- x86_64宿主上以模拟方式运行arm64镜像，须先注册qemu-user的binfmt（Debian/Ubuntu：`apt install qemu-user-static`）。
- 脚本不运行QEMU端到端测试，改动进入产物的源码时，打tag之前仍须按§8.2运行。

GitHub Actions（`.github/workflows/build.yml`，arm64 runner）在每次推送时运行`make check`并构建产物；推送`v*` tag时另外发布release，附带`gk3boot.efi`（第二级，嵌有执行端）、`gk3boot-stage1.efi`（第一级）、`version`、`commit`（构建所用的提交）与`SHA256SUMS`。

### 8.5 使用方

- **ROM**：local manifest将本仓库钉在发布tag上、检出至`bootable/gk3boot`（`libgk3core`由Soong直接编译）；`device/huawei/gaokun3/prebuilt-gk3boot/`中的`gk3boot.lock`钉住同一版本、提交与两个EFI程序的sha256，构建之前由下载脚本从release获取产物。第二级打进boot镜像的second段，第一级装进vendor（§7）。
- **安装器**：安装器仓库以submodule `installer/backend/third_party/gk3boot`引用本仓库，按源码编入`libgk3core`。
