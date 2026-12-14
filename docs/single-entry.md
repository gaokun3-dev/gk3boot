# gk3boot 单入口重构与启动链路整理

> **这是 2026-12-09 的方案，已被取代，不是现行设计。** 现行设计以 [README](../README.md) §1–§6 为准：外层（Visor 或 systemd-boot）选系统，安装之后不再改它的配置；gk3boot 只启动 Android，分成固定路径的第一级与版本目录里的第二级；"其他系统"写 `menu-force` 后冷复位；fail-open 永不返回。
>
> 第 1–7 节是当时的现状与方案，只作历史保留，没有按实现逐条修订。与实现不符的主要有：§2 的 `menu-disabled`、由 gk3boot 链式加载 Windows、默认系统存进 GK3 记录、`next=sdboot-menu`；§3 的"开机按住音量键"呼出（实际是电源键加音量键，单独按音量是 Visor 的手势）、返回 `EFI_SUCCESS` 的 fail-open、"损坏时换槽没做"（已实现）；§4 的 `next_kind`、完整 `recovery.img`、`fastboot flash recovery` 与收编救援系统；§5 的 `DEFERRED_TAKEOVER`；§6 的方案 A（实现的是第一级 + 版本目录 + 登记文件的两级结构，也不是那里的方案 B，见 README §4）；§7 的验收项。第 8 节的实测结果仍可作背景参考，其中 ⑤、⑨ 已按 12-13 的现状补充、更新。

本方案以"只保留一个 Android 启动入口"为主线，重新划分 systemd-boot 与 gk3boot 的职责，并一并收口第三方 Recovery、救援系统、开机菜单、开机画面衔接和 gk3boot 自身的更新。第 8 节是 2026-12-05 至 12-09 前置探针与菜单第一版的实测结果。

两条硬要求：**UI 要自明其意；绝不为菜单拖慢启动**——不按键时开机路径上不加任何等待。

## 1. 现状与问题（12-09 时，历史）

```
UEFI ──► systemd-boot（菜单 6–7 项）
           ├── gk3boot / gk3prev         （HAL 改写 loader.conf，维护 +N / .staged）
           ├── Android 直连 A / B        （依赖 ESP 内核副本，四处写入点各自同步）
           ├── gk3boot-tools / 救援系统  （独立条目）
           ├── 第三方 Recovery           （条目写死槽位，换槽后失效）
           └── Windows
```

- **多处同步**：直连条目 `<mid>-android-{a,b}.conf` 与 ESP 上 `<mid>/android/slot_{a,b}/` 的内核副本是引入 gk3boot 之前的设计（systemd-boot 读不了 `boot_x`），后来沿用为后备。凡是写 `boot_x` 的组件都要同步它们：OTA postinstall、执行端 `flash:boot_x`、Live 安装器、Windows 安装器。引入 recovery-as-boot 之后，`force_normal_boot` 的判据也要在这几处分别实现。
- **与 systemd-boot 耦合过深**：HAL 要改写 `loader.conf` 的 `default`，维护 `+N` 启动计数、`.staged`、`gk3prev` 与 `gk3boot-tools.conf`。
- **菜单难用**：6–7 个条目，有两对同名（两条 `Android`、两条 `Android (previous loader)`），只能用按键操作。用户反馈"条目太乱、选择难、对不用原装键盘的用户不友好"。
- **外部条目写死槽位**：gaokun3-dev/gk3boot#1 修的就是这类问题，第三方 Recovery 条目里的 `androidboot.slot_suffix` 换槽后没人更新，OrangeFox 按旧槽读动态分区元数据，四个分区都挂载不上。
- **后备条目没派上过用场**：实际使用中还没出现过 gk3boot 自身失效、只能靠直连条目启动的情况。

## 2. 目标结构（历史方案，已被取代）

```
UEFI ──► systemd-boot（timeout menu-disabled：不读按键，直接启动 gk3boot）
           └── 固定路径 EFI/gk3boot/gk3boot.efi
                 ├── 开机时按住音量键：gk3boot 菜单（可触摸）
                 │     └── Android / Windows / fastboot 执行端 / AOSP Recovery
                 │         第三方 Recovery / 救援系统 / 更多启动项（systemd-boot 菜单）/ 关机
                 ├── 默认 Android：自动选槽（损坏时切换另一槽）、按 BCB 分派
                 ├── 默认 Windows：直接链式加载 bootmgfw（不冷复位）
                 └── 无法恢复时：屏显原因并返回 systemd-boot 菜单
```

**保留 systemd-boot，但不再让它做选择。** 固件只认 `EFI/BOOT/BOOTAA64.EFI`，systemd-boot 留着当启动器和"更多启动项"菜单。`menu-hidden` 不行：它在启动时读 100 ms 按键，开机时按住的音量键会在这里被读走、弹出 systemd-boot 自己的菜单（第 8 节 ⑥）；`menu-disabled` 不读按键（`refs/systemd-v257/src/boot/boot.c` 的 `run()`），而入口返回后照样显示菜单（同一函数中 `image_start()` 返回后置 `menu = true`），"更多启动项"不受影响。

**Windows 由 gk3boot 直接链式加载。** 用户装我们的系统的前提就是关掉 BitLocker，启动链度量变了也无妨。这样默认 Windows 的用户也经 gk3boot，按住音量键同样能进菜单，而且不用为"转去 Windows"多走一次固件自检。默认系统因此要从 `LoaderEntryDefault`（systemd-boot 自己会读、会直接启动 Windows）挪进 GK3 记录，由 gk3boot 读；Android 里"重启到 Windows"同样改成写 GK3 记录的 `next=windows`、由 gk3boot 链式加载。本机固件拉得起 bootmgfw 已实测（第 8 节 ⑧）。

"更多启动项"走现有的 `next=sdboot-menu` 路径，返回 `EFI_SUCCESS`，systemd-boot 停在不倒计时的菜单上。

## 3. Android 只保留一个条目（历史方案，已被取代）

条目指向不带版本号的固定路径（例如 `EFI/gk3boot/gk3boot.efi`），Android 相关的逻辑全部收进 gk3boot。

- **选槽与损坏切换**：当前槽的 `boot_x` 读不出或 SHA-1 校验不过时，自动切到另一槽（`gk3boot.c` 注释里原定由完整版实现，目前直接 fail-open）。
- **多目标引导**：统一承接正常系统、AOSP Recovery（已有）、第三方 Recovery、fastboot 执行端和救援系统。
- **开机菜单**（取代 `gk3boot-tools.conf`；`efi/boot/menu.c`，已在开发机上跑通）：
  - 呼出方式是**开机后按住音量键**：gk3boot 一启动就读一次 PMIC 上音量键此刻的电平（第 8 节 ⑤，约 13 µs），不按就照常启动，开机路径上没有任何等待。不用按键事件，是因为固件不会把 Logo 期间按下的键留给 gk3boot（第 8 节 ③）。
  - 提示语只能写"开机后按住音量键"：按住音量下再按电源键，机器不开机（第 8 节 ⑦）。
  - 菜单只列这一次走得通的项：recovery 要这一槽的 `boot_x` 带 recovery，刷机模式要 ESP 上有执行端，Windows 要有 bootmgfw。
  - 中英双语（字形取自 GNU Unifont，构建时只挑用到的字），大按钮；音量上 / 下移动，电源键确认（扫描码见第 8 节 ①），也可直接点选。触摸只在菜单弹出后才启动（629 ms），映射用默认值就对。
  - 执行端仍可经 BCB 或从 Android 重启进入。
- **清理历史遗留**：删除直连条目、ESP 上的内核副本、`gk3prev`、`.staged`、`gk3boot-tools.conf`；移除 HAL 对 `loader.conf` 的改写，以及 postinstall、执行端和两套安装器中同步 ESP 的逻辑；不再保留 `persist.vendor.gaokun3.gk3boot` 的 `off` 与 `observe` 模式（单入口之后没有直连条目可退）。
- **重新设计 fail-open**：删掉直连条目后，fail-open 没有可跳的目标；只剩一个 Android 条目时，systemd-boot 的启动计数也不再起作用（计数用尽的条目仍是唯一匹配 `default` 的项）。改为由 gk3boot 自己处理可恢复的异常（换槽、进执行端）；确实起不来时在屏幕上显示原因，然后返回 `EFI_SUCCESS` 退回 systemd-boot 菜单，保证还能进 Windows，而不是冷复位后陷入启动循环。
- **HAL 回收目录的规则要跟着改**：现在 HAL 每次开机都会删除 `EFI/gk3boot/` 下没有任何条目引用的目录，只留 `log/`（[`device/huawei/gaokun3/boot_control/Gk3Boot.cpp`](https://github.com/gaokun3-dev/gaokun-android/blob/dev/device/huawei/gaokun3/boot_control/Gk3Boot.cpp) 回收未引用版本目录那一段）。新布局里不靠条目引用的文件（固定路径的 `gk3boot.efi`、第 4 节的 `recovery.img`、执行端的 `fastboot.img`）都要列入保留名单。

## 4. 第三方 Recovery 与救援系统（历史方案，已被取代）

以 gaokun3-dev/gk3boot#1 为基础，统一收进 gk3boot：

- **动态内核加载**：ramdisk 取自 ESP，内核与 DTB 取自 `boot_x`，按 BCAB 的选槽结果动态注入 `androidboot.slot_suffix`；不改 BCB、不扣 tries、不计入 `boot_streak`。
- **入口收口**：取消独立的 systemd-boot 条目，改为从 gk3boot 菜单进入，或在 GK3 记录的 `next_kind` 里新增一种类型（现有 `sdboot-menu`、`slot`、`windows`），由设置里的"启动选项"与执行端菜单写入。`adb reboot recovery` 仍进 crDroid 自带的 Recovery，保留 OTA sideload。
- **ESP 存放完整 `recovery.img`**：OrangeFox 构建出的完整 `recovery.img` 放在 ESP 固定路径，gk3boot 从中取 ramdisk 和镜像头里的 cmdline，内核与 DTB 仍取自 `boot_x`。这样能保留 OrangeFox 设备树需要的 `androidboot.selinux=permissive`（#1 现在沿用 `boot_x` 的 cmdline，进 OrangeFox 时 SELinux 仍是 enforcing），还能用镜像头的 SHA-1 顺带校验文件完整性。
- **统一刷写方式**：由执行端完成，`fastboot flash recovery <img>` 写到 ESP 固定位置，用法与常规 Android 设备一致。
- **收编救援系统**：安装器的救援系统（`<mid>-rescue*.conf`）也是"ESP 上的 initrd + 槽内核"，沿用同一套机制。

## 5. 开机画面衔接（历史方案，已被取代；时间线仍可参考）

目标是从按电源键到 Android 开机动画全程不出现文字、不明显闪黑。2026-12-09 实测的时间线（以华为 Logo 出现为 0 秒，`menu-hidden` 下冷开机）：

| 阶段 | 时间 |
|---|---|
| 华为 Logo（固件、隐藏的 systemd-boot、gk3boot） | 0 – 2.7 s |
| 内核日志滚屏（simpledrm 接管后 fbcon 输出），中间黑屏一闪约 0.4 s | 2.7 – 8.8 s |
| 黑屏一闪（msm 接管） | 8.8 – 9.2 s，约 0.4 s |
| 开机动画 | 9.2 s 起 |
| 锁屏 | 14.9 s |

原先预估"msm 接管到开机动画约 7 秒黑屏"不成立。**破坏观感的主要是约 6 秒的内核日志滚屏**，所以步骤按收益重新排序：

1. **内核早期不清屏**：开启 `FRAMEBUFFER_CONSOLE_DEFERRED_TAKEOVER`；Android 的 cmdline 去掉 `console=tty0`，执行端与救援系统保留，方便排障。收益最大、风险最小。
2. **gk3boot 重绘固件 Logo**：经 GOP 按原坐标重绘 ACPI BGRT 里的 Logo（第 8 节 ②），仓库里不用存华为 Logo。菜单提示（如果保留）也画在这个画面上；提示文字的取舍在实机看过观感后定。
3. **不显示 systemd-boot 菜单**：`timeout menu-disabled`（第 2 节）。双系统设备同样适用：Windows 由 gk3boot 启动，菜单里有"Windows"和"更多启动项"。
4. **msm 沿用固件显示状态（降为可选）**：剩下的只是两次约 0.4 秒的黑屏一闪，收益小、风险大，等前三步做完再评估。若要做：在 linux-patches 的 android flavor 里，检测到固件已点亮屏幕时，msm 沿用现有状态（DPU 管线、双 DSI 的 PHY 与 PLL、IOMMU 映射、时钟与电源），面板跳过复位与初始化命令。两项风险：
   - **触摸会停在 I2C 模式**：固件每次开机都由 `TouchPanelInit` 先拉高 gpio174、再拉高 gpio99 复位触摸芯片，芯片因此以 I2C HID 模式启动；Android 的 `himax-spi` 能用，靠的是之后以 gpio174 低电平再重载一次芯片固件（[`patches/kernel/dts/0001-arm64-dts-gaokun3-drive-ts-mode-gpio174-low.patch`](https://github.com/gaokun3-dev/gaokun-android/blob/dev/patches/kernel/dts/0001-arm64-dts-gaokun3-drive-ts-mode-gpio174-low.patch)）。如果这次重载只来自面板复位，跳过面板复位后 Android 里触摸就会失灵。实现前要先确认 `himax-spi` 自己会不会复位芯片。
   - 判断能否沿用的条件必须保守，状态不确定就退回完整初始化。SurfaceFlinger 首次提交时会不会短暂闪烁，实现后上机确认。

## 6. gk3boot 自身的更新（历史方案，已被取代）

现在新槽首次开机仍由旧版 gk3boot 引导，开机完成后 HAL 才启用新版，所以新系统必须兼容旧版 gk3boot。迁移 recovery-as-boot 时就碰到过：旧版不会加 `force_normal_boot`，只能让 postinstall 先删掉指向旧入口的条目、直接启用新版，并在设备树里加构建检查。

**采用方案 A：OneShot 试启动。** postinstall 把新版写进一个临时条目，经 `LoaderEntryOneShot` 试启动一次；开机完成后 HAL 覆盖正式的 `gk3boot.efi` 并删除临时条目；新版启动失败时，下一次开机自动回到旧版。日常仍只有一个条目，正常路径下新系统总由新版引导。

覆盖正式文件时，FAT 上没有原子替换，写到一半断电就只剩一个坏的唯一入口。建议做法：先写 `gk3boot.efi.new`、`fsync`、读回比对，再把旧文件改名留作备份，最后把新文件改名成正式文件。两次改名之间入口短暂缺失；万一断在这里，systemd-boot 找不到文件会停在菜单上，仍能进 Windows 或接键盘处理。

方案 B（两级结构，长期备选，本轮不做）：ESP 上只留一个基本不变的外层，负责选槽、扣 tries、读取并校验 `boot_x`，再启动 `boot_x` 的 second 段里的 gk3boot（second 段在镜像头 SHA-1 的校验范围内），使 gk3boot 随槽更新与回滚，OTA 期间不写 ESP。代价：扣 tries 必须放在外层，进 Recovery 又不能扣，所以外层仍要识别 BCB；second 段不含 gk3boot 的镜像要由外层直接引导，外层仍须保留完整启动逻辑；刷回旧版 `boot.img` 时旧版 gk3boot 会读到新版写的 GK3 记录，而现在的 `gk3_rec_validate` 遇到版本号不同就判无效并重建，会丢掉迁移标记与双系统设置，记录格式要改成向后兼容地扩展；还要改 ROM 构建流程，把 gk3boot 打进 second 段，`fastboot.img` 的存放也要另行设计。工作量远高于方案 A，下一个版本周期内做不完。

## 7. 切换与验收（历史方案，已被取代）

上述改造在下一个版本一次完成，不拆中间阶段：

- **由新系统的 HAL 完成新旧布局交接，以新版 gk3boot 成功引导为前提**：OTA 时由 postinstall 安排新版 gk3boot 的 OneShot 试启动；旧版安装器全新安装的设备没试启动过，由 HAL 安排一次。新版 gk3boot 成功进入 Android 之后，HAL 才写入唯一的正式条目，并清理直连条目、内核副本、`gk3prev`、`.staged` 与 `gk3boot-tools.conf`（保留用户自己加的条目）。交接完成前旧条目完整保留，新版的 fail-open 仍可退回直连条目。
- **回滚到旧版 ROM 要兼容**：旧版 HAL 与 postinstall 会按旧布局重写 ESP（gk3boot 条目、`loader.conf` 的 `default`、直连条目）。新旧布局要能互相接替：回滚后正常开机，再升级时也能切回新布局。新条目的命名与 `default` 规则围绕这一点设计。
- **安装器同步**：Live 安装器与 Windows 安装器改为写新布局；旧版安装器装出的系统交给上面的 HAL 交接流程。
- **外部与配套**：发版前与 gaokun3-dev/gk3boot#1 的作者定下第三方 Recovery 的入口约定；开机画面相关的 gk3boot、内核配置、Android cmdline 同版合入。
- **验收**：两套安装器全新安装、上一版本 OTA 升级、回滚到上一版本、双系统切换（含 gk3boot 菜单里的"Windows"）、第三方 Recovery、开机菜单（按键与触摸两种呼出、菜单内触摸操作）、"系统菜单"回到 systemd-boot、执行端入口、`boot_x` 损坏自动换槽、新版 gk3boot 试启动失败回退、开机画面全流程，以及开机菜单用过触摸之后 Android 里的触摸。

## 8. 前置探针的实测结果（2026-12-05 至 12-09；背景）

用 `efi/probe/` 的只读探针经 systemd-boot 条目进入，开发机 BIOS 2.16，配合拍照和开机录像。

### ① systemd-boot 交出控制权后 gk3boot 能读按键

能。按键全部来自固件按键驱动的 `SimpleTextInEx` 句柄 `VenHw(d7f58a0e-bed2-4b5a-bb43-8ab23dd0e2b0)`：

| 物理键 | 扫描码 | UEFI 含义 |
|---|---|---|
| 音量上 | `0x0001` | `SCAN_UP` |
| 音量下 | `0x0002` | `SCAN_DOWN` |
| 电源键（短按） | `0x0102` | `SCAN_SUSPEND` |

每次按下只产生一个事件，按住不放不重复。

### ② 固件提供 BGRT

ACPI 里有 BGRT（`status=0x1`，`type=0`）：Logo 是 768×321、24 位的 BMP，偏移 (896, 639)，正好在 2560×1600 横屏上居中。GOP 当前模式是横屏 2560×1600。

### ③ 隐藏 systemd-boot 菜单后用按键呼出

`timeout menu-hidden` 下：不按键时直接进 Android，Logo 一直停到内核接管；**看到 Logo 后按住音量下，叫不出菜单**，也没有触发固件自己的任何功能。原因是 systemd-boot 只在启动时等 100 ms 读一次按键事件（`refs/systemd-v257/src/boot/boot.c` 的 `run()` 中 `console_key_read(&key, 100 * 1000)`），而按下的那一个事件早在它之前就被消耗了。实际上要恰好在这 100 ms 里按下才行，做不到；Logo 期间连按要试好几次开机才能撞上一次。同理，Logo 期间按下的键也留不到 gk3boot 读，按键事件做不了呼出方式。

### ⑤ PMIC 上音量键的电平可以直接读

固件按键驱动 ButtonsDxe（`5bd181db-…`）不靠按下事件：它每次轮询都读 PMIC 上按键此刻的电平、自己比前后状态。照它的读法（反汇编见 `menu.c` 与 `gk3probe.c` 的 `step_pon`）：PwrOn 协议（`9ba45b66-…`）第 0x18 号函数读电源键（参数 0, 0）和音量下（RESIN，参数 0, 1）；PmicGpio 协议（`4bc5c6d7-…`）第 0x38 号函数读音量上（参数 1, 5, 0，值不为 1 算按下）。`gk3probe.pon` 上机核对：两个键各自按住、同时按住都读得对，一次约 13 µs。12-13 同样核对了电源键：读到的是实时电平，不是锁存值（只在按住期间为 1，探针开始时开机那一按已经松开、读到 0）；同时按住电源键与音量下约 3 秒，没有引起复位或关机。

### ⑥ 按住的音量键会被 menu-hidden 的 systemd-boot 读走

按住音量上开机，弹出的是 systemd-boot 自己的菜单（按住的那一下在它的 100 ms 里变成了一个按键事件）；同样操作音量下那一次没被读走，进了 gk3boot 菜单。所以要用 `menu-disabled`。

### ⑦ 按住音量下时按电源键不开机

两个音量键单独按住开机都不触发固件热键（不进 BIOS 设置、不出 F12 菜单）；但按住音量下再按电源键，机器不开机，只能先开机再按住。

### ⑧ 本机固件能链式加载 Windows 启动管理器

开发机没装 Windows，用 Windows ADK 10.1.28000 WinPE 加载项里的 ARM64 `bootaa64.efi`（即 `bootmgfw.efi`，3,120,648 字节）放到 ESP 的 `\EFI\Microsoft\Boot\bootmgfw.efi`：gk3boot 菜单里出现"启动 Windows"，经 OneShot 冷复位后由 systemd-boot 拉起，停在 Windows Boot Manager 的报错页（`0xc000000f`，没有 BCD），即启动管理器已经在跑。"ego 不能 chain load"在 BIOS 2.16 上不成立。

**未查清**：之后每次开机都进这个报错页、回不了 Android，删掉 `bootmgfw.efi` 才恢复。

12-09 排除了固件：BIOS 2.16 全部模块里只有 HwBcdOneKey 含 `\EFI\Microsoft` 路径。它在 ReadyToBoot 时把 `gBS->StartImage` 换成自己的函数（`0x28dc` 写 BootServices+0xD0，替换函数 `0x26d4`），只在被启动的镜像是 `bootmgfw.efi` 或 `\EFI\Boot\bootaa64.efi`（`0x1968`）且 BCD 检查不过时改去 WINPE 卷（`0x2094` → `0x2394`），其余一律调原来的 `StartImage`，不会自己去拉 bootmgfw。QcomBds 里没有 bootmgfw 字符串。开发机 NVRAM 里唯一的 `Boot0000`（"Windows Boot Manager(PCIe-8 SSD 512GB)"）实读只到 `HD(1, GPT, 825eaf3a-…, 0x800, 0x96000)`，即 ESP，没有文件节点，启动它时 QcomBds 补上 `\EFI\BOOT\BOOTAA64.EFI`。所以那次循环只能是 systemd-boot 自己选了 `auto-windows`：要么是某个 `LoaderEntry*` 变量，要么是 gk3boot 的双系统逻辑在 bootmgfw 出现后生效（写 OneShot、或"默认 Windows"时关机后转去 Windows）。具体是哪一条还没实测。

### ⑨ Visor 作外层引导器的试用（12-09）

协作者提议让 gk3boot 只启动 Android、选系统交给外层的 [Visor](https://github.com/IO-ZetZor/Visor-BootManager)。原版（ed4ddb9）在本机画面正常，但音量键、电源键、触摸都不能用：它的横排布局用左右键换条目，上下键只在条目行和电源图标行之间切焦点；电源键报的 `0x0102` 不当确认；触摸不调华为的启动协议。给它打的补丁在 org fork 的 [`gaokun3` 分支](https://github.com/gaokun3-dev/Visor-BootManager/tree/gaokun3)：

- `autoboot` 时先读 PMIC 电平（与 ⑤ 同一套），按住任一音量键就显示菜单；
- `0x0102` 当回车；上下键在全部条目和电源动作之间环形移动；
- 菜单要显示时才启动华为触摸，用触摸屏自己的那个 AbsolutePointer；
- 本机 `GetState` 没有新数据也返回成功（见附节），Visor 原来"读到成功就一直读"的循环会卡死整个菜单，改成状态不变就停。

实测：sd-boot `timeout menu-hidden`、默认项指向 Visor，Visor `autoboot=1`。不按键时 Visor 在 0.14 s 交给 gk3boot；开机后按住音量下，Visor 显示菜单，触摸在菜单出现前已启动好（GUI 初始化约 0.7 s，只在显示菜单时发生）；音量键、电源键、触摸都能用。fork 现已改为菜单第一帧画出后才启动触摸，菜单出现约 0.6 s 后可用。

要注意的 Visor 行为：原版默认的 `selfheal` 会新建 `Boot####` 并改写 `BootOrder`，本机要写 `selfheal=0`（fork 已把它与 `restore_fallback` 的缺省都改为 0）；`boot.conf` 写了 `timeout` 就忽略 NVRAM 的 `LoaderConfigTimeout`。12-09 时 `LoaderConfigTimeoutOneShot=menu-force` 只改 timeout、压不住 `autoboot=1`，fork 里已改成由 timeout 变量决定是否显示菜单（1cb1acd，经 938b2ca 合入），`menu-force` 现在优先于 `autoboot`。条目 ID：BLS 条目取 `.conf` 文件名的主干（`gk3-android.conf` → `gk3-android`，systemd-boot 下则带 `.conf`），自动发现的 Windows 启动管理器固定为 `windows-boot-manager`。

### ④ 黑屏时长

见第 5 节的时间线：只有两次约 0.4 秒的一闪，主要问题是约 6 秒的内核日志滚屏。

### 附：UEFI 阶段的触摸

固件提供触摸屏的 `EFI_ABSOLUTE_POINTER_PROTOCOL`（设备 `VenHw(e7f58a0e-bed2-4b5a-bb43-8ab23dd0e20b)`，x 0–4096、y 0–4100；另有一个 ConsoleIn 汇总句柄，坐标换算到 0–65536），但**开机时只挂出协议、不碰硬件**，直接读永远是初始值。要让它工作，需要两步，缺一不可：

1. 调华为私有协议 `8d59d323-c654-4ae7-7b15-f25904992a42` 的启动函数（接口第 2 个字段）：打开 I2C、读 HID 描述符、起 40 ms 轮询定时器。**实测耗时 629 ms**。接口第 1 个字段的最低字节是"已启动"标记，重复调用无害。
2. 紧接着调同一协议的 GPIO 函数（接口第 3 个字段，无参数）：把 gpio174 拉低。只做第 1 步时只能收到一份报告，之后芯片不再送数据。

之后 `GetState` 返回的 `ActiveButtons` 为 `0x7` 表示按下、`0x4` 表示抬起。注意本机固件在没有新数据时 `GetState` 也返回 `EFI_SUCCESS`（规范要求 `EFI_NOT_READY`），要靠比较前后状态判断有没有新触点。以上来自对 BIOS 2.16 的 `I2cTouchPanel`（`8c88da42-7ca9-40b6-9fd3-473b8a77cc5a`）与 `TouchPanelInit` 的反汇编，并已在开发机上验证。坐标与屏幕像素的对应关系：菜单第一版用默认映射（触摸 x/y 线性对应 GOP 横屏的 x/y），实机点哪项就选中哪项。
