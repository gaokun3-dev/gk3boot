# gk3boot 单入口重构与启动链路整理

本方案以"只保留一个 Android 启动入口"为主线，重新划分 systemd-boot 与 gk3boot 的职责，并一并收口第三方 Recovery、救援系统、开机菜单、开机画面衔接和 gk3boot 自身的更新。第 8 节是 2026-12-05 至 12-09 前置探针的实测结果，前面各节已经按它修订。

## 1. 现状与问题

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

## 2. 目标结构

```
UEFI ──► systemd-boot（只负责选择操作系统，菜单隐藏）
           ├── Windows                   （保持原样，不改变启动链度量）
           └── Android ──► 固定路径 EFI/gk3boot/gk3boot.efi
                             ├── 正常启动：自动选槽（损坏时切换另一槽）、按 BCB 分派
                             ├── 开机窗口内按音量键或触摸屏幕：gk3boot 菜单（可触摸）
                             │     └── Android / Windows / fastboot 执行端 / AOSP Recovery
                             │         第三方 Recovery / 救援系统 / 系统菜单 / 关机
                             └── 无法恢复时：屏显原因并返回 systemd-boot 菜单（保底进 Windows）
```

**保留 systemd-boot，只用于选系统。** 固件只认 `EFI/BOOT/BOOTAA64.EFI`；如果让 gk3boot 取代 systemd-boot，就得由它接管 Windows 引导和多系统菜单，改动大、收益有限。"重启到 Windows"和默认系统继续经 `LoaderEntryOneShot` / `LoaderEntryDefault` 实现，Windows 始终由 systemd-boot 启动。若改由 gk3boot 直接加载 Windows，启动链度量会变，开了 BitLocker 的设备可能要恢复密钥。

**systemd-boot 菜单隐藏后，按键叫不出来（第 8 节 ③）。** 所以没有键盘的用户进系统菜单、进 Windows，都只能经 gk3boot 菜单：

- "Windows"：走现有的 `go_windows()`，写 `LoaderEntryOneShot` 后冷复位，由 systemd-boot 启动 Windows。不改变 Windows 的启动链；代价是多过一次固件自检（约 5 秒）。日常以 Windows 为默认的用户不走这条路。
- "系统菜单"：走现有的 `next=sdboot-menu` 路径，返回 `EFI_SUCCESS`，systemd-boot 停在不倒计时的菜单上。

## 3. Android 只保留一个条目

条目指向不带版本号的固定路径（例如 `EFI/gk3boot/gk3boot.efi`），Android 相关的逻辑全部收进 gk3boot。

- **选槽与损坏切换**：当前槽的 `boot_x` 读不出或 SHA-1 校验不过时，自动切到另一槽（`gk3boot.c` 注释里原定由完整版实现，目前直接 fail-open）。
- **多目标引导**：统一承接正常系统、AOSP Recovery（已有）、第三方 Recovery、fastboot 执行端和救援系统。
- **开机菜单**（取代 `gk3boot-tools.conf`）：
  - gk3boot 启动时先清空按键缓冲区，留出一个**从 gk3boot 启动开始计时**的窗口（1–2 秒），读取与校验 `boot_x` 的耗时算在窗口里。
  - 呼出方式是窗口内**按一下**音量键（或键盘方向键），或者**触摸屏幕**。固件的按键驱动只在按下的瞬间产生一个事件，按住不放不会重复（第 8 节 ③），所以提示文字要写"按"，不能写"按住"。
  - 触摸启动要 629 ms（第 8 节），必须放在窗口里与读取、校验 `boot_x` 一起算，不能另外排队。窗口长度在测出 `boot_x` 读取加校验的实际耗时后定。
  - 菜单是大按钮，可触摸；音量上 / 下移动，电源键确认（扫描码见第 8 节 ①）。
  - 执行端仍可经 BCB 或从 Android 重启进入。
- **清理历史遗留**：删除直连条目、ESP 上的内核副本、`gk3prev`、`.staged`、`gk3boot-tools.conf`；移除 HAL 对 `loader.conf` 的改写，以及 postinstall、执行端和两套安装器中同步 ESP 的逻辑；不再保留 `persist.vendor.gaokun3.gk3boot` 的 `off` 与 `observe` 模式（单入口之后没有直连条目可退）。
- **重新设计 fail-open**：删掉直连条目后，fail-open 没有可跳的目标；只剩一个 Android 条目时，systemd-boot 的启动计数也不再起作用（计数用尽的条目仍是唯一匹配 `default` 的项）。改为由 gk3boot 自己处理可恢复的异常（换槽、进执行端）；确实起不来时在屏幕上显示原因，然后返回 `EFI_SUCCESS` 退回 systemd-boot 菜单，保证还能进 Windows，而不是冷复位后陷入启动循环。
- **HAL 回收目录的规则要跟着改**：现在 HAL 每次开机都会删除 `EFI/gk3boot/` 下没有任何条目引用的目录，只留 `log/`（[`device/huawei/gaokun3/boot_control/Gk3Boot.cpp`](https://github.com/gaokun3-dev/gaokun-android/blob/dev/device/huawei/gaokun3/boot_control/Gk3Boot.cpp) 回收未引用版本目录那一段）。新布局里不靠条目引用的文件（固定路径的 `gk3boot.efi`、第 4 节的 `recovery.img`、执行端的 `fastboot.img`）都要列入保留名单。

## 4. 第三方 Recovery 与救援系统

以 gaokun3-dev/gk3boot#1 为基础，统一收进 gk3boot：

- **动态内核加载**：ramdisk 取自 ESP，内核与 DTB 取自 `boot_x`，按 BCAB 的选槽结果动态注入 `androidboot.slot_suffix`；不改 BCB、不扣 tries、不计入 `boot_streak`。
- **入口收口**：取消独立的 systemd-boot 条目，改为从 gk3boot 菜单进入，或在 GK3 记录的 `next_kind` 里新增一种类型（现有 `sdboot-menu`、`slot`、`windows`），由设置里的"启动选项"与执行端菜单写入。`adb reboot recovery` 仍进 crDroid 自带的 Recovery，保留 OTA sideload。
- **ESP 存放完整 `recovery.img`**：OrangeFox 构建出的完整 `recovery.img` 放在 ESP 固定路径，gk3boot 从中取 ramdisk 和镜像头里的 cmdline，内核与 DTB 仍取自 `boot_x`。这样能保留 OrangeFox 设备树需要的 `androidboot.selinux=permissive`（#1 现在沿用 `boot_x` 的 cmdline，进 OrangeFox 时 SELinux 仍是 enforcing），还能用镜像头的 SHA-1 顺带校验文件完整性。
- **统一刷写方式**：由执行端完成，`fastboot flash recovery <img>` 写到 ESP 固定位置，用法与常规 Android 设备一致。
- **收编救援系统**：安装器的救援系统（`<mid>-rescue*.conf`）也是"ESP 上的 initrd + 槽内核"，沿用同一套机制。

## 5. 开机画面衔接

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
3. **隐藏 systemd-boot 菜单**：`timeout menu-hidden`。实测不会撞上固件自检的按键（第 8 节 ③）。纯 Android 设备直接启用；双系统设备已有默认系统和"重启到 Windows"，加上 gk3boot 菜单里的"Windows"一项，也可以同步隐藏。
4. **msm 沿用固件显示状态（降为可选）**：剩下的只是两次约 0.4 秒的黑屏一闪，收益小、风险大，等前三步做完再评估。若要做：在 linux-patches 的 android flavor 里，检测到固件已点亮屏幕时，msm 沿用现有状态（DPU 管线、双 DSI 的 PHY 与 PLL、IOMMU 映射、时钟与电源），面板跳过复位与初始化命令。两项风险：
   - **触摸会停在 I2C 模式**：固件每次开机都由 `TouchPanelInit` 先拉高 gpio174、再拉高 gpio99 复位触摸芯片，芯片因此以 I2C HID 模式启动；Android 的 `himax-spi` 能用，靠的是之后以 gpio174 低电平再重载一次芯片固件（[`patches/kernel/dts/0001-arm64-dts-gaokun3-drive-ts-mode-gpio174-low.patch`](https://github.com/gaokun3-dev/gaokun-android/blob/dev/patches/kernel/dts/0001-arm64-dts-gaokun3-drive-ts-mode-gpio174-low.patch)）。如果这次重载只来自面板复位，跳过面板复位后 Android 里触摸就会失灵。实现前要先确认 `himax-spi` 自己会不会复位芯片。
   - 判断能否沿用的条件必须保守，状态不确定就退回完整初始化。SurfaceFlinger 首次提交时会不会短暂闪烁，实现后上机确认。

## 6. gk3boot 自身的更新

现在新槽首次开机仍由旧版 gk3boot 引导，开机完成后 HAL 才启用新版，所以新系统必须兼容旧版 gk3boot。迁移 recovery-as-boot 时就碰到过：旧版不会加 `force_normal_boot`，只能让 postinstall 先删掉指向旧入口的条目、直接启用新版，并在设备树里加构建检查。

**采用方案 A：OneShot 试启动。** postinstall 把新版写进一个临时条目，经 `LoaderEntryOneShot` 试启动一次；开机完成后 HAL 覆盖正式的 `gk3boot.efi` 并删除临时条目；新版启动失败时，下一次开机自动回到旧版。日常仍只有一个条目，正常路径下新系统总由新版引导。

覆盖正式文件时，FAT 上没有原子替换，写到一半断电就只剩一个坏的唯一入口。建议做法：先写 `gk3boot.efi.new`、`fsync`、读回比对，再把旧文件改名留作备份，最后把新文件改名成正式文件。两次改名之间入口短暂缺失；万一断在这里，systemd-boot 找不到文件会停在菜单上，仍能进 Windows 或接键盘处理。

方案 B（两级结构，长期备选，本轮不做）：ESP 上只留一个基本不变的外层，负责选槽、扣 tries、读取并校验 `boot_x`，再启动 `boot_x` 的 second 段里的 gk3boot（second 段在镜像头 SHA-1 的校验范围内），使 gk3boot 随槽更新与回滚，OTA 期间不写 ESP。代价：扣 tries 必须放在外层，进 Recovery 又不能扣，所以外层仍要识别 BCB；second 段不含 gk3boot 的镜像要由外层直接引导，外层仍须保留完整启动逻辑；刷回旧版 `boot.img` 时旧版 gk3boot 会读到新版写的 GK3 记录，而现在的 `gk3_rec_validate` 遇到版本号不同就判无效并重建，会丢掉迁移标记与双系统设置，记录格式要改成向后兼容地扩展；还要改 ROM 构建流程，把 gk3boot 打进 second 段，`fastboot.img` 的存放也要另行设计。工作量远高于方案 A，下一个版本周期内做不完。

## 7. 切换与验收

上述改造在下一个版本一次完成，不拆中间阶段：

- **由新系统的 HAL 完成新旧布局交接，以新版 gk3boot 成功引导为前提**：OTA 时由 postinstall 安排新版 gk3boot 的 OneShot 试启动；旧版安装器全新安装的设备没试启动过，由 HAL 安排一次。新版 gk3boot 成功进入 Android 之后，HAL 才写入唯一的正式条目，并清理直连条目、内核副本、`gk3prev`、`.staged` 与 `gk3boot-tools.conf`（保留用户自己加的条目）。交接完成前旧条目完整保留，新版的 fail-open 仍可退回直连条目。
- **回滚到旧版 ROM 要兼容**：旧版 HAL 与 postinstall 会按旧布局重写 ESP（gk3boot 条目、`loader.conf` 的 `default`、直连条目）。新旧布局要能互相接替：回滚后正常开机，再升级时也能切回新布局。新条目的命名与 `default` 规则围绕这一点设计。
- **安装器同步**：Live 安装器与 Windows 安装器改为写新布局；旧版安装器装出的系统交给上面的 HAL 交接流程。
- **外部与配套**：发版前与 gaokun3-dev/gk3boot#1 的作者定下第三方 Recovery 的入口约定；开机画面相关的 gk3boot、内核配置、Android cmdline 同版合入。
- **验收**：两套安装器全新安装、上一版本 OTA 升级、回滚到上一版本、双系统切换（含 gk3boot 菜单里的"Windows"）、第三方 Recovery、开机菜单（按键与触摸两种呼出、菜单内触摸操作）、"系统菜单"回到 systemd-boot、执行端入口、`boot_x` 损坏自动换槽、新版 gk3boot 试启动失败回退、开机画面全流程，以及开机菜单用过触摸之后 Android 里的触摸。

## 8. 前置探针的实测结果（2026-12-05 至 12-09）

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

`timeout menu-hidden` 下：不按键时直接进 Android，Logo 一直停到内核接管；**看到 Logo 后按住音量下，叫不出菜单**，也没有触发固件自己的任何功能。原因是 systemd-boot 只在启动时等 100 ms 读一次按键事件（`refs/systemd-v257/src/boot/boot.c:2929`），而按下的那一个事件早在它之前就被消耗了。实际上要恰好在这 100 ms 里按下才行，做不到。

### ④ 黑屏时长

见第 5 节的时间线：只有两次约 0.4 秒的一闪，主要问题是约 6 秒的内核日志滚屏。

### 附：UEFI 阶段的触摸

固件提供触摸屏的 `EFI_ABSOLUTE_POINTER_PROTOCOL`（设备 `VenHw(e7f58a0e-bed2-4b5a-bb43-8ab23dd0e20b)`，x 0–4096、y 0–4100；另有一个 ConsoleIn 汇总句柄，坐标换算到 0–65536），但**开机时只挂出协议、不碰硬件**，直接读永远是初始值。要让它工作，需要两步，缺一不可：

1. 调华为私有协议 `8d59d323-c654-4ae7-7b15-f25904992a42` 的启动函数（接口第 2 个字段）：打开 I2C、读 HID 描述符、起 40 ms 轮询定时器。**实测耗时 629 ms**。接口第 1 个字段的最低字节是"已启动"标记，重复调用无害。
2. 紧接着调同一协议的 GPIO 函数（接口第 3 个字段，无参数）：把 gpio174 拉低。只做第 1 步时只能收到一份报告，之后芯片不再送数据。

之后 `GetState` 返回的 `ActiveButtons` 为 `0x7` 表示按下、`0x4` 表示抬起。注意本机固件在没有新数据时 `GetState` 也返回 `EFI_SUCCESS`（规范要求 `EFI_NOT_READY`），要靠比较前后状态判断有没有新触点。以上来自对 BIOS 2.16 的 `I2cTouchPanel`（`8c88da42-7ca9-40b6-9fd3-473b8a77cc5a`）与 `TouchPanelInit` 的反汇编，并已在开发机上验证。坐标与屏幕像素的对应关系还没校准，在菜单的第一版里用屏幕上的目标实测。
