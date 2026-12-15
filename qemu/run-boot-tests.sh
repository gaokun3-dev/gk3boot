#!/usr/bin/env bash
# gk3boot 的 QEMU 测试（容器内；宿主上用 scripts/test-boot.sh 一键跑）：第一级 efi/stage1/stage1.c + 第二级 efi/boot/gk3boot.c。
#
#   bash qemu/run-boot-tests.sh [real linux-a … action-normal action-tries …]   默认全跑（没有真 boot.img 时跳过 real）
#
# 环境：BOOT_VERSION（gk3boot 版本串）、BOOTIMG（真 gaokun3 boot.img，可无）、GK3_TEST_KERNEL（通用 arm64 vmlinuz，可无 →
#       qemu/fetch-test-kernel.sh 从 Debian 取一份进 build/cache/）、VISOR_EFI（Visor 的 visor_aa64.efi，可无；给了才跑
#       visor-*）、FBI_IMG / FBI_MODULES（执行端端到端，见下面的 exec-*）
#
# 测试盘的 ESP 是 s1 布局（fixture.py mkdisk --layout s1）：外层 systemd-boot（loader.conf timeout 0）→ 条目 →
# 第一级 \EFI\gk3boot\gk3boot.efi。第二级不在 ESP 上：boot_a、boot_b 镜像（header v2）的 second 段里各放一份本次构建的
# gk3boot.efi（fixture.py mkdisk --second-a/--second-b，缺省 real）。第一级选槽、为未确认的槽扣 tries，从这一槽的 second 段
# 加载第二级，选槽结果经 LoadOptions 交给它（第一级 ABI 2：gk3.s1= gk3.s1abi=2 gk3.s1slot= gk3.s1sel= gk3.s1tried=
# [gk3.s1bad=]）。第二级的 ESP 日志里有收到的 load_options 与 "s1: first stage …" 一行，Android 的 cmdline 里有
# androidboot.gk3boot.s1（check_boot.py 从期望的 load_options 推出）。
# 条目：场景给了第二级的选项时是测试条目 gk3-s1test.conf（排在最前，是默认项），否则是单一条目 gk3-android.conf。
# 每个场景都是：造测试盘 → QEMU（AAVMF + systemd-boot 257.13）→ 收串口 → 盘前后比对（只准多出 \EFI\gk3boot\log\boot-*.txt，
# misc 另由 check_misc.py 逐字节判）→ check_boot.py 判定。
#
# 观察模式（测试条目带 gk3.observe=1；第一级不扣 tries，第二级每次写 ESP 日志、不写 misc）：
#   real     boot_a = 真 gaokun3 boot.img（zboot 内核，second 段换成本次构建的第二级），实机 misc，gk3.slot=a：决策、读盘、
#            SHA1、cmdline 与实机 /proc/cmdline 逐字节对拍（去掉新增的 androidboot.bootloader / gk3boot.*）；交接后它在 virt
#            上一行也不打（没有 PL011 驱动，zboot stub 也不出声），只能从 QEMU -d int 看 CPU 进了内核虚拟地址，45 秒后停掉
#   linux-a  boot_a = Debian 通用内核 + 测试 initramfs + 带标记的 QEMU dtb，实机 misc（_a 已成功）→ /init 打出 cmdline、
#            dtb 标记、initrd 标记 → 关机：DTB 表、LoadFile2、LoadOptions 三条通路都通。acpi=off：固件自己也装 DTB 表，要被盖掉
#   linux-b  misc 改成 _b 15/6 未成功 → 第一级选 _b（观察模式不扣）、第二级"会扣 tries 6→5"但不写（盘比对：misc 逐字节未变）；
#            boot_b 的 cmdline 超过 511 字节（头 + extra_cmdline 拼接）且带一个旧的 androidboot.slot_suffix（要被替换）
#   force-a  同 linux-b 的 misc，选项加 gk3.slot=a → 第一级只加载 _a 的第二级（gk3.s1sel=forced，不扣），实际启动 _a（event=forced）
#   strictnx linux-a 换 AAVMF 的 strict-NX 固件（镜像保护最严的 edk2 配置）：缓冲区 LoadImage 的内核会不会被拒
#   espfull  linux-a + ESP 一个字节都不剩：建日志目录 VOLUME_FULL，记在屏幕上，照样交接（写日志失败不能挡启动）
#   badsha   boot_a 坏一个 kernel 字节（头里的 id 不变）→ SHA1(id) 不对 → fail-open：写日志、原因上屏幕、fail-open 菜单
#            （gk3.menupick=poweroff 当作选了关机）→ 由 gk3boot 关机；不写 OneShot、不复位，misc 逐字节不变
#
# 动作模式（不带 gk3.observe）：同一块盘、同一个变量库连开几次，每次都比对 misc 前后（check_misc.py）。分派开关缺省开：
# 记录还没有迁移标记时第一次开机做首跑迁移（BCB 为空也做），记录的 flags 多 bit0、留一份日志：
#   miscerr          _b 15/6 未成功：第一级扣 tries（6→5）、写 BCAB、预置 OneShot；之后第二级读 misc 时 EIO（QEMU blkdebug，
#                    规则在第一次写盘之后生效）→ fail-open（menupick=poweroff）→ 关机之前撤销第一级预置的 OneShot；记录不变
#   action-normal    实机 misc（_a 已成功）、记录里有旧 HAL 与旧版第二级留下的停用字段 → 正常启动 _a；BCB / BCAB / VAB 逐字节
#                    不变，记录 streak=1、首跑迁移、停用字段（含版本块 389–527）清零、版本块只有 last_slot=a；第二次开机 ESP
#                    零写入、屏幕上一行不打
#   action-tries     _b 15/3 未成功、"Android"从不标成功：第 1–3 次由第一级各扣 1（3→2→1→0，CRC 对，gk3.s1tried=1）、预置
#                    OneShot，第二级不再扣；第 4 次第一级落到 _a（event=fallback、记 GK3 事件、写一份日志），第 5 次仍在 _a 但
#                    不再重复记（没有新日志）；last_slot 随之 b→a
#   bcb-present      BCB = boot-recovery --wipe_data，gk3.dispatch=0 → 照常启动 _a、BCB 原样；第一次记 BCB_IGNORED 事件 + 日志，
#                    第二次不重复
#   vab-merging      VAB 合并中、active 槽 _b 不可启动 → 第一级不回落到 _a（gk3.s1sel=merging）→ 第二级要进执行端 why=merging，
#                    它没有嵌入执行端 → fail-open（在按键菜单之前，gk3.menupick=poweroff 用在 fail-open 菜单上）→ gk3boot 关机；
#                    misc 一个字节不变
#   bcb-dispatch     gk3.dispatch=1 + 已迁移的 GK3 记录 + wipe BCB，第二级没有嵌入执行端 → 记日志、照常启动、BCB 原样（不消费）
#   migrate          gk3.dispatch=1、没有迁移标记、存量 wipe BCB → 首跑迁移：只清不执行、置标记
#   exec-missing     同 bcb-dispatch，BCB 换成 bootonce-bootloader
#   hint-last-slot   BCAB 的 CRC 坏了、记录的 last_slot = b → 第一级按提示槽 _b（gk3.s1sel=bcab_invalid）、不写 BCAB → 启动 _b
#   hint-nos2        同上，但 boot_b 没有 second 段 → 第一级改加载 _a 的第二级（gk3.s1slot=a）→ 第二级启动 _a、不写 BCAB
#
# boot_x 损坏（README §5.3）：只对内容错误换槽，读取错误不写 BCAB；两槽都能启动（misc 变体 both-ok）：
#   boot-corrupt-switch  第一级从 boot_a 的 second 段加载第二级 → 它发现 boot_a 的 SHA1(id) 不对 → BCAB 里 _a 标不可启动（15/0）、
#                        事件 boot_corrupt、预置 OneShot、冷复位 → 第一级换到 _b → 启动 _b（event=fallback）；同一次 QEMU 里两次开机
#   boot-ioerr           blkdebug 让 boot_a 整份读出 EIO（第一级读的头与 second 段不受影响）→ 不标不可启动、不换槽 → fail-open；
#                        misc 逐字节不变
#   boot-corrupt-default 同 boot-corrupt-switch，但外层的默认项是 Windows（LoaderEntryDefault=auto-windows，ESP 上有假的
#                        bootmgfw.efi），第一次开机经 HAL 关机钩子写的 OneShot 进来（OTA 装好后的重启）：第二级复位之前不预置 OneShot
#                        的话，第二次开机进的是 Windows
#
# recovery放在boot里（BOARD_USES_RECOVERY_AS_BOOT）：boot_a的ramdisk多出first_stage_ramdisk/与system/bin/recovery：
#   rab-normal       动作模式、BCB空 → 正常启动，cmdline最后多一项androidboot.force_normal_boot=1；首跑迁移那一次留一份日志
#   rab-recovery     gk3.dispatch=1、已迁移记录、wipe BCB：#1–#3不加force_normal_boot启动boot_a（= recovery），BCB原样、
#                    不扣tries、不计boot_streak、分派计数1→3，交给recovery之前预置LoaderEntryOneShot = LoaderEntrySelected
#                    （README §5.7）；#4同一份BCB第4次 → why=recovery_loop，第二级没有嵌入执行端 →
#                    入口自己清BCB、记recovery_loop事件、计数清零，照常启动Android（带force_normal_boot）；
#                    #5再写同一份BCB ⇒ 从1数起，又交给recovery；#6冒充recovery做完清掉BCB → 正常启动
#
# 执行端端到端（要 FBI_IMG / FBI_MODULES，见下面 need_exec；scripts/test-executor.sh 一键。执行端 = fastboot.img + 测试 overlay，
# 构建时嵌进另编的一份第二级（make -C efi B=… FASTBOOT_IMG=…），放进 boot_a、boot_b 的 second 段）：
#   exec-bootloader  BCB=bootonce-bootloader → 入口清 BCB、预置 OneShot、用 boot_a 的内核 + 嵌在第二级里的执行端起来 → /init 起
#                    gadget（dummy_udc）+ 真 gk3-fastbootd（TCP）→ 宿主 fastboot getvar all、reboot bootloader（守护进程写 BCB、
#                    退出码 0）→ 冷重启又进执行端 → getvar all、reboot → Android（cmdline 带 androidboot.gk3boot.executor=1）
#   exec-wipe        BCB=--wipe_data（已迁移）→ 执行端免确认擦 userdata / metadata → 重启 → Android；userdata 头 4 KiB 全零
#   exec-bootloop    已确认的 _a 连续 5 次没开机完成 → 执行端 why=bootloop → fastboot reboot → Android（ok_streak 清零）
#   exec-tools       测试条目（gk3.action=fastboot gk3.dispatch=0，经 OneShot）→ 执行端（专用条目，不预置 OneShot）；分派关 ⇒
#                    reboot bootloader 原地重起（11）；之后 reboot → gk3-android.conf → 第一级 → 第二级 → Android
#   exec-other-systems  测试条目（gk3.action=menu，经 OneShot）→ 执行端挂上 efivarfs、主菜单列出 Other systems（外层有
#                    CONFIG_TIMEOUT_ONE_SHOT）→ 测试钩子按 up up ok 选它 → gk3-fastbootd --loader-menu 写
#                    LoaderConfigTimeoutOneShot=menu-force → 重启 → systemd-boot 停在菜单上、不倒计时
#
# 启动菜单（efi/boot/menu.c，README §5.5、§5.6；QEMU 里没有 PMIC 按不了键，用 gk3.menupick 当作选了某一项，它只用在本次运行
# 第一次要显示的菜单上）：
#   menu-poweroff    选关机 → 什么都不启动、QEMU 自己关掉
#   menu-other       选其他系统 → LoaderConfigTimeoutOneShot=menu-force → 冷复位 → systemd-boot 停在菜单上、不倒计时
#   menu-recovery    boot_a 是 recovery-as-boot 结构，选恢复模式 → 不加 force_normal_boot 启动 boot_a；misc 不变；
#                    交接之前 LoaderEntryOneShot = LoaderEntrySelected（gk3-s1test.conf，README §5.7）
#   menu-fastboot    boot_a 的 second 段换成另编的一份第二级（嵌入的执行端是测试 initramfs），选刷机模式 → 执行端（boot_a 的
#                    内核 + 它，执行端的 cmdline）；预置 OneShot 同上；misc 不变
#   menu-fastboot-none 第二级没有嵌入执行端，选刷机模式 → 菜单里没有这一项，按"启动 Android"处理
#   menu-fox         EFI/gk3recovery/ramdisk.img 在，选第三方 Recovery → boot_a 的内核 + 这一份 initrd；misc 不变；预置 OneShot
#   menu-fox-absent  没有 ramdisk.img，选第三方 Recovery → 不可用，按"启动 Android"处理
#   failopen-menu    两个 boot_x 都损坏（内容错误）、没有执行端：第 1、2 次开机第二级先后标 _a、_b 不可启动后冷复位 →
#                    第 3 次第一级两槽都不可启动（gk3.s1sel=noslot）→ 第二级 fail-open 菜单（menupick=poweroff）→ 关机，
#                    不再复位、不写 OneShot；BCAB 两槽都是 tries 0，记两条 boot_corrupt
#   failopen-keys    fail-open 菜单画出来（不给 menupick），串口敲"上、回车"选关机 → 由 gk3boot 关机；菜单画出之后的日志
#                    只进 ESP 日志，不经 ConOut 叠在菜单上（屏幕上 menu: items 之后没有 menu.c 的行）
#   failopen-handoff BCB=bootonce-bootloader → 预置 OneShot（README §5.7）→ 交给执行端失败（boot_x 的内核以 MZ 开头但不是 PE，
#                    LoadImage 报 UNSUPPORTED）→ fail-open → 串口按键选关机 → 关机之前撤销这次预置的 OneShot：
#                    关机之后 LoaderEntryOneShot 不在，下一次开机外层照常启动默认项
#   failopen-idle    （不在缺省列表）fail-open 不给 menupick → 300 秒没有输入 → 由 gk3boot 关机；菜单之后的日志同上
#
# 两级加载（第一级 efi/stage1/stage1.c）。boot_x 的 second 段放本次构建的第二级（real）、没有（none）、假第二级 qemu/fake-s2.c
# （print / return / reset：带第二级的标记，先在串口上打出自己的 FilePath、LoaderEntrySelected 与收到的 LoadOptions），
# 或标记写着 s1abi=1 的同一份假第二级：
#   s1-boot             实机 misc（_a 已成功），second 段是带执行端的第二级（同发布的构建）→ 第一级从 boot_a 的 second 段加载它
#                       （gk3.s1tried=0），不写 misc → 动作模式启动 Android，cmdline 带 androidboot.gk3boot.executor=1；
#                       BCAB 逐字节不变，版本块不变（last_slot 事先就是 a）
#   s1-options          测试条目带 gk3.slot=b 与过时的 gk3.s1* / gk3.ver / gk3.trial 等词 → 第一级去掉这些词、原样转交
#                       gk3.slot=b，加载 _b 的第二级（gk3.s1sel=forced）→ 启动 _b（event=forced）
#   s1-tried            _b 15/6 未成功、BCB 为空 → 第一级扣到 5（只扣一次）、写 BCAB、预置 OneShot；第二级看到 gk3.s1tried=1，
#                       不写 BCAB、不再预置
#   s1-bcb              _b 15/6 未成功 + BCB：#1 存量 wipe BCB（没有迁移标记）→ 第一级不扣；第二级首跑迁移清掉 BCB、启动
#                       Android，由它扣 6→5、写 BCAB、预置 OneShot；#2 wipe BCB、boot_b 带 recovery → 交给 recovery，谁都不扣
#   s1-nos2             active 槽 _b（15/6 未成功）的镜像没有 second 段 → 第一级标 _b 不可启动（gk3.s1bad=b6）、启动 _a；
#                       第二级记 boot_corrupt（_b，aux 6）与 fallback
#   s1-abi1             同上，但 _b 的 second 段是标记写着 s1abi=1 的假第二级 → 同样拒绝（aux 6），假第二级一次也没起来
#   s1-s2-return        _b 的 second 段是立即返回的假第二级 → 第一级扣过 tries 后加载它、它返回 → 撤销预置的 OneShot、
#                       标 _b 不可启动（aux 8）→ 启动 _a
#   s1-merging-other    VAB 合并中、active 槽 _b 的镜像没有 second 段 → 第一级不标不扣，改加载 boot_a 的第二级（打印 FilePath
#                       的假第二级）：gk3.s1slot=b gk3.s1sel=merging，虚拟路径是 \EFI\gk3boot\boot_a；misc 不变
#   s1-s2-reset         _b 15/3、second 段是立即冷复位的假第二级、外层的默认项是 Windows：第 1–3 次开机第一级各扣 1、预置 OneShot
#                       （复位后外层仍进 gk3-android.conf）→ 第 4 次 tries 用完，落到 _a（event=fallback）；Windows 一次也没启动
#   s1-record-newer     记录的版本号是 2（以后的格式）→ 第二级不重建、不写；misc 逐字节不变
#   s1-none             两槽都没有 second 段 → 第一级标 _a 不可启动、两槽都试过 → 终止路径：LoaderConfigTimeoutOneShot=menu-force
#                       → 冷复位 → systemd-boot 停在菜单上；记录不变
#   s1-longopts         _b 15/6 未成功、条目的 options 900 多个字符，交给第二级的 LoadOptions 放不下：与槽无关，第一级不标
#                       任何一槽、还回为 _b 扣的那一次、撤销 OneShot，走终止路径；misc 逐字节不变
#   s1-tab              条目的 options 以制表符分隔 gk3.observe=1、_b 15/6 未成功 → 第一级同样看到它（gk3_s1_opts_ascii），不扣
#                       tries；第二级收到以空格相连的词，观察模式；misc 逐字节不变
#   s1-badopt           _b 15/6 未成功、条目带不合法的 gk3.observe=2 → 第一级按没给处理、扣 tries、预置 OneShot → 第二级在检查
#                       选项之前接手这份 OneShot → fail-open → 串口按键选关机 → 关机之前撤销它（README §5.7）
#   s1-bad-poweroff     active 槽 _b 的镜像没有 second 段 → 第一级标 _b 不可启动（gk3.s1bad=b6）、加载 _a 的第二级 →
#                       menupick=poweroff：关机之前照样把 boot_corrupt 写进 GK3 记录，boot_streak 不动
#   s1-bad-fox          同上，条目是第三方 Recovery（gk3.initrd=）→ 用 boot_a 的内核启动 ESP 上的 ramdisk，交接之前写记录
#   s1-bad-failopen     第一级同 s1-bad-poweroff；条目带 gk3.action=fastboot、第二级没有嵌入执行端 → fail-open（menupick=poweroff）
#                       → 关机；fail-open 时照样写记录
#   s1-refund-recovery  _b 15/6 未成功、boot_b 带 recovery，menupick=recovery → 第一级扣到 5、预置 OneShot → 第二级交给 recovery
#                       之前把这一次还回去（README §5.5）：BCAB 回到 15/6，misc 逐字节不变，OneShot 照常留给 recovery
#   s1-refund-poweroff  _b 15/6 未成功，menupick=poweroff → 第一级扣到 5 → 第二级还回这一次、撤销第一级预置的 OneShot 后
#                       关机；misc 逐字节不变
# visor-*（给了 VISOR_EFI 才跑）：外层换成 Visor（fixture.py mkdisk --visor，boot.conf 按安装器写入的内容），第一级、第二级照旧。
# Visor 的图形菜单不往串口打字，菜单出没出来看它写在 ESP 上的 \EFI\visor\boot.log（qemu/check_visor.py）：
#   visor-boot        boot.conf (b)（只有 Android，autoboot=1）→ gk3-android → 第一级 → 第二级 → Android，不出菜单；
#                     #2 boot_a 的 second 段换成假第二级：Visor 给的条目 ID（LoaderEntrySelected）是 gk3-android
#   visor-oneshot     boot.conf (a)（有 Windows，autoboot=0）、默认项设成 Windows，HAL 关机钩子写了 OneShot=gk3-android → 不出菜单
#                     启动 Android；第二级发现 boot_a 内容损坏 → 标 _a 不可启动、预置 OneShot、复位 → 仍不出菜单启动 gk3-android →
#                     第一级换到 _b；Windows 一次也没启动
#   visor-menu-force  boot.conf (a)，两槽都没有 second 段 → 第一级写 LoaderConfigTimeoutOneShot=menu-force → 复位 →
#                     Visor 显示菜单、不倒计时，什么都不启动
#   visor-other       boot.conf (b)，gk3-android.conf 带 gk3.menupick=other → 第二级写 menu-force → 复位 → Visor 显示菜单
#                     （autoboot=1 也一样）
set -uo pipefail
cd "$(dirname "$0")/.."
O=build/qemu-boot
C=build/cache/linux
P=$O/prep
BOOT_VERSION=${BOOT_VERSION:-dev}
CODE=/usr/share/AAVMF/AAVMF_CODE.no-secboot.fd
CODE_NX=/usr/share/AAVMF/AAVMF_CODE.secboot.strictnx.fd
VARS0=/usr/share/AAVMF/AAVMF_VARS.fd
FX="python3 qemu/fixture.py"
PROC_VEC=test/vectors/proc-cmdline-20261005.txt
SCEN=("$@")
if [ ${#SCEN[@]} -eq 0 ]; then
    SCEN=(linux-a linux-b force-a strictnx espfull badsha
          miscerr action-normal action-tries bcb-present vab-merging bcb-dispatch migrate exec-missing hint-last-slot hint-nos2
          boot-corrupt-switch boot-ioerr boot-corrupt-default
          rab-normal rab-recovery
          menu-poweroff menu-other menu-recovery menu-fastboot menu-fastboot-none menu-fox menu-fox-absent failopen-menu
          failopen-keys failopen-handoff
          s1-boot s1-options s1-tried s1-bcb s1-nos2 s1-abi1 s1-s2-return s1-merging-other s1-s2-reset s1-record-newer
          s1-none s1-longopts s1-tab s1-badopt s1-bad-poweroff s1-bad-fox s1-bad-failopen
          s1-refund-recovery s1-refund-poweroff)
    [ -n "${VISOR_EFI:-}" ] && [ -s "${VISOR_EFI:-}" ] && SCEN+=(visor-boot visor-oneshot visor-menu-force visor-other)
    [ -n "${FBI_IMG:-}" ] && [ -s "${FBI_IMG:-}" ] && [ -s "${FBI_MODULES:-/nonexistent}/order" ] && \
        SCEN+=(exec-bootloader exec-wipe exec-bootloop exec-tools exec-other-systems)
    [ -n "${BOOTIMG:-}" ] && [ -f "$BOOTIMG" ] && SCEN=(real "${SCEN[@]}")
fi
RESULTS=()
say() { printf '\n\033[1m▶ %s\033[0m\n' "$*"; }

echo "▶ 构建 EFI（gnu-efi $(dpkg-query -W -f='${Version}' gnu-efi)，systemd-boot $(dpkg-query -W -f='${Version}' systemd-boot-efi)，" \
     "QEMU $(dpkg-query -W -f='${Version}' qemu-system-arm)，AAVMF $(dpkg-query -W -f='${Version}' qemu-efi-aarch64)）"
make -s -C efi VERSION="${VERSION:-dev}" BOOT_VERSION="$BOOT_VERSION" 2>&1 | grep -v 'LOAD segment with RWX' || exit 1
[ -f build/efi/gk3boot.efi ] || { echo "✗ 没有 gk3boot.efi"; exit 1; }
[ -f build/efi/gk3boot-stage1.efi ] || { echo "✗ 没有 gk3boot-stage1.efi"; exit 1; }

# s2variant 输出目录 执行端：同一份源码另编一份第二级（make 的 B= 换个输出目录），把这个 initramfs 当执行端嵌进去
# （FASTBOOT_IMG=…）；产物是 输出目录/gk3boot.efi，标记与本次构建的第二级相同
s2variant() {
    local out=$1 img=$2
    rm -rf "$out"
    if ! make -s -C efi B="$PWD/$out" FASTBOOT_IMG="$PWD/$img" BOOT_VERSION="$BOOT_VERSION" "$PWD/$out/gk3boot.efi" \
        > "$out.log" 2>&1; then
        grep -v 'LOAD segment with RWX' "$out.log"
        echo "✗ 带执行端的第二级 $out/gk3boot.efi 编不出来（执行端 $img）"
        return 1
    fi
    LC_ALL=C grep -qaF "gk3boot-second s1abi=2 $BOOT_VERSION" "$out/gk3boot.efi" || { echo "✗ $out/gk3boot.efi 里没有标记"; return 1; }
    echo "  带执行端的第二级：$out/gk3boot.efi（$(stat -c %s "$out/gk3boot.efi") 字节，执行端 $(basename "$img") $(stat -c %s "$img") 字节）"
}

# ---------------------------------------------------------------- 准备：测试内核、initramfs、dtb、boot.img
say "准备测试载荷"
if [ -n "${GK3_TEST_KERNEL:-}" ]; then
    mkdir -p "$C" && cp "$GK3_TEST_KERNEL" "$C/vmlinuz" && echo "GK3_TEST_KERNEL $(sha256sum "$C/vmlinuz" | cut -c1-16)…" > "$C/vmlinuz.version"
fi
bash qemu/fetch-test-kernel.sh "$C" || { echo "✗ 取不到测试内核（离线？给 GK3_TEST_KERNEL=…，或 GK3_DEBIAN_MIRROR=…）"; exit 1; }
rm -rf "$P" && mkdir -p "$P"
gcc -static -nostdlib -ffreestanding -fno-stack-protector -fno-pie -no-pie -O2 -Wall -Werror \
    -Wl,--build-id=none -o "$P/init" qemu/init.c || exit 1
RUN=$(head -c 6 /dev/urandom | od -An -tx1 | tr -d ' \n')
IMARK=gk3-initrd-$RUN
$FX initramfs --init "$P/init" --marker "$IMARK" --out "$P/initramfs.cpio.gz" || exit 1
IMARK_RAB=gk3-initrd-rab-$RUN
$FX initramfs --init "$P/init" --marker "$IMARK_RAB" --out "$P/initramfs-rab.cpio.gz" --rab || exit 1
IMARK_FOX=gk3-initrd-fox-$RUN     # 冒充第三方 Recovery（EFI/gk3recovery/ramdisk.img）的 initramfs
$FX initramfs --init "$P/init" --marker "$IMARK_FOX" --out "$P/initramfs-fox.cpio.gz" || exit 1
IMARK_EXE=gk3-initrd-exe-$RUN     # 冒充执行端（嵌进另编的一份第二级）的 initramfs，menu-fastboot、failopen-handoff 用
$FX initramfs --init "$P/init" --marker "$IMARK_EXE" --out "$P/initramfs-exe.cpio.gz" || exit 1
python3 qemu/qemu_run.py --dumpdtb "$P/virt.dtb" --machine-opts acpi=off || exit 1
for s in a b; do
    $FX fdt-mark "$P/virt.dtb" "$P/dtb-$s.dtb" gk3,fixture-marker "gk3boot-dtb-$s-$RUN" || exit 1
done
# boot_a：普通长度；boot_b：> 511 字节（切进 extra_cmdline）+ 一个旧的 slot_suffix（gk3_cmdline_android 要换掉它）。
# second 段由 fixture.py mkdisk 按 --second-a/--second-b 放进去（缺省本次构建的第二级）
CL_A="console=ttyAMA0 panic=-1 androidboot.hardware=gaokun3 gk3fixture=linux-a"
PAD=$(printf 'x%.0s' $(seq 1 560))
CL_B="console=ttyAMA0 panic=-1 androidboot.hardware=gaokun3 androidboot.slot_suffix=_z gk3pad=$PAD gk3fixture=linux-b"
$FX mkbootimg --kernel "$C/vmlinuz" --ramdisk "$P/initramfs.cpio.gz" --dtb "$P/dtb-a.dtb" --cmdline "$CL_A" \
    --name linux-a --out "$P/linux-a.img" || exit 1
$FX mkbootimg --kernel "$C/vmlinuz" --ramdisk "$P/initramfs.cpio.gz" --dtb "$P/dtb-b.dtb" --cmdline "$CL_B" \
    --name linux-b --out "$P/linux-b.img" || exit 1
# boot_a、boot_b的recovery-as-boot版：base cmdline里故意带一个force_normal_boot（gk3_cmdline_android总是去掉它，要时再加）
$FX mkbootimg --kernel "$C/vmlinuz" --ramdisk "$P/initramfs-rab.cpio.gz" --dtb "$P/dtb-a.dtb" \
    --cmdline "$CL_A androidboot.force_normal_boot=1" --name linux-a-rab --out "$P/linux-a-rab.img" || exit 1
$FX mkbootimg --kernel "$C/vmlinuz" --ramdisk "$P/initramfs-rab.cpio.gz" --dtb "$P/dtb-b.dtb" \
    --cmdline "$CL_B androidboot.force_normal_boot=1" --name linux-b-rab --out "$P/linux-b-rab.img" || exit 1
for v in b-active b-try3 bcb-wipe bcb-wipe-migrated merging bcb-bootloader-migrated bootloop bcab-bad both-ok; do
    $FX misc --variant $v --out "$P/misc-$v.bin" || exit 1
done
# 标记写着第一级 ABI 1 的假第二级（s1-abi1）：gk3-fake-s2-print.efi 的标记改一个字节，PE 其余不动
python3 - build/efi/gk3-fake-s2-print.efi "$P/fake-s2-abi1.efi" <<'EOF' || exit 1
import sys
b = open(sys.argv[1], "rb").read()
old, new = b"gk3boot-second s1abi=2 fake-print\0", b"gk3boot-second s1abi=1 fake-print\0"
assert b.count(old) == 1, "gk3-fake-s2-print.efi 里的标记不是恰好一处"
open(sys.argv[2], "wb").write(b.replace(old, new))
print("  标记写着 s1abi=1 的假第二级：%s" % sys.argv[2])
EOF
# 带执行端的第二级：执行端是测试 initramfs（menu-fastboot、failopen-handoff）
S2EXE=build/efi-exe/gk3boot.efi
s2variant build/efi-exe "$P/initramfs-exe.cpio.gz" || exit 1

S2EXEC=build/efi-exec/gk3boot.efi            # exec-*：执行端 = fastboot.img + 测试 overlay
S2EXECK=build/efi-exec-keys/gk3boot.efi      # exec-other-systems：同上，overlay 里另有按键
rm -rf build/efi-exec build/efi-exec-keys
if [ -n "${FBI_IMG:-}" ] && [ -s "${FBI_IMG:-}" ] && [ -s "${FBI_MODULES:-/nonexistent}/order" ]; then
    $FX exec-initrd --img "$FBI_IMG" --modules "$FBI_MODULES" --out "$P/exec.initrd" || exit 1
    # exec-other-systems：主菜单第 0 项起，up 绕到最后一项 Power off，再 up 是 Other systems，ok 选它
    $FX exec-initrd --img "$FBI_IMG" --modules "$FBI_MODULES" --out "$P/exec-keys.initrd" --keys "up up ok" || exit 1
    # 编不出来（例如执行端超过 efi/Makefile 的 4 MiB 预算）时 exec-* 在 need_exec 失败
    s2variant build/efi-exec "$P/exec.initrd"
    s2variant build/efi-exec-keys "$P/exec-keys.initrd"
fi
if [ -n "${VISOR_EFI:-}" ] && [ -s "${VISOR_EFI:-}" ]; then
    echo "  外层 Visor：$(LC_ALL=C grep -aoE '[0-9]+\.[0-9]+\.[0-9]+-[0-9A-Za-z.+-]+' "$VISOR_EFI" | head -1) sha256=$(sha256sum "$VISOR_EFI" | cut -c1-16)…"
else
    echo "  外层 Visor：没有（visor-* 场景不跑；给 VISOR_EFI）"
fi

# ---------------------------------------------------------------- 一次运行
mget() { python3 -c 'import json,sys;print(json.load(open(sys.argv[1])).get(sys.argv[2]) or "")' "$1/manifest.json" "$2"; }
# s1opts 外层选项 槽 种类 tried [s1bad]：第一级交给第二级的 LoadOptions（gk3_s1_loadopts 的写法，这里独立拼一遍）：
# 外层选项（已去掉 gk3.s1* / gk3.ver= / gk3.trial= 的词）在前，以一个空格接上第一级的键。第一级与第二级同一次构建，版本相同
s1opts() {
    printf '%s%sgk3.s1=%s gk3.s1abi=2 gk3.s1slot=%s gk3.s1sel=%s gk3.s1tried=%s%s' "$1" "${1:+ }" "$BOOT_VERSION" \
        "$2" "$3" "$4" "${5:+ gk3.s1bad=$5}"
}

# run_one 名字 目录 槽 种类 [qemu_run 额外参数...] -- [check_boot 参数...]：观察模式经第一级的一次启动（第一级不扣 tries，
# 第二级每次写 ESP 日志，misc 不变）；槽与种类是第一级交来的 gk3.s1slot / gk3.s1sel
run_one() {
    local name=$1 d=$2 slot=$3 sel=$4 rc=0
    shift 4
    local q=() c=()
    while [ $# -gt 0 ] && [ "$1" != -- ]; do q+=("$1"); shift; done
    [ $# -gt 0 ] && shift
    c=("$@")
    $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/before.json" || return 1
    python3 qemu/qemu_run.py --code "$CODE" --disk "$d/disk.img" --vars "$d/vars.fd" --log "$d/serial.log" \
        --timeout 900 "${q[@]}" || rc=1
    $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/after.json" || return 1
    echo "盘的前后比对："
    local out r
    out=$($FX diff "$d/before.json" "$d/after.json"); r=$?
    printf '%s\n' "$out" | sed 's/^/  /'
    [ $r = 0 ] || rc=1
    rm -f "$d/boot-0.txt"
    if [ "$name" = espfull ]; then
        $FX esp-get "$d/disk.img" "$d/manifest.json" "EFI/gk3boot/log/boot-0.txt" "$d/boot-0.txt" 2>/dev/null
    else
        $FX esp-get "$d/disk.img" "$d/manifest.json" "EFI/gk3boot/log/boot-0.txt" "$d/boot-0.txt" || rc=1
    fi
    python3 qemu/check_boot.py --label "$name" --serial "$d/serial.log" --logfile "$d/boot-0.txt" \
        --manifest "$d/manifest.json" --version "$BOOT_VERSION" \
        --load-options "$(s1opts "$(mget "$d" gk3boot_options)" "$slot" "$sel" 0)" "${c[@]}" || rc=1
    vis "$d" LoaderEntryOneShot "(absent)" || rc=1
    return $rc
}

# 动作模式的一次启动：act_run 场景 目录 序号 [OneShot]。用全局数组 Q（qemu_run 额外参数）、C（check_boot 参数）、
# M（check_misc 参数）、S1（第一级交来的 槽 种类 tried [s1bad]，每个场景开头重置为 a boot 0）。盘和变量库接着上一次用
# （这才是"每次开机"）。OneShot：跑完之后 LoaderEntryOneShot 的期望值，缺省不存在（第一级扣 tries 时、交给 recovery /
# 执行端 / 第三方 Recovery 时把它写成 LoaderEntrySelected，README §5.7）。
act_run() {
    local name=$1 d=$2 k=$3 os=${4:-(absent)} rc=0 r out nl
    say "$name #$k"
    $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/before-$k.json" || return 1
    $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-before-$k.bin" || return 1
    python3 qemu/qemu_run.py --code "$CODE" --disk "$d/disk.img" --vars "$d/vars.fd" --log "$d/serial-$k.log" \
        --timeout 900 "${Q[@]}" || rc=1
    $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/after-$k.json" || return 1
    $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-after-$k.bin" || return 1
    echo "盘的前后比对（misc 交给 check_misc.py）："
    out=$($FX diff "$d/before-$k.json" "$d/after-$k.json" --allow-misc --new-logs-out "$d/newlogs-$k.txt"); r=$?
    printf '%s\n' "$out" | sed 's/^/  /'
    [ $r = 0 ] || rc=1
    rm -f "$d/log-$k.txt"
    [ "$(wc -l < "$d/newlogs-$k.txt")" -le 1 ] || { echo "✗ 一次启动多出不止一份日志"; rc=1; }
    nl=$(head -1 "$d/newlogs-$k.txt")
    if [ -n "$nl" ]; then $FX esp-get "$d/disk.img" "$d/manifest.json" "$nl" "$d/log-$k.txt" || rc=1; fi
    python3 qemu/check_boot.py --label "$name#$k" --serial "$d/serial-$k.log" --logfile "$d/log-$k.txt" \
        --manifest "$d/manifest.json" --version "$BOOT_VERSION" --mode action \
        --load-options "$(s1opts "$(mget "$d" gk3boot_options)" "${S1[@]}")" "${C[@]}" || rc=1
    vis "$d" LoaderEntryOneShot "$os" || rc=1
    echo "misc（BEFORE → AFTER）："
    python3 qemu/check_misc.py "$d/misc-before-$k.bin" "$d/misc-after-$k.bin" "${M[@]}" || rc=1
    return $rc
}

vis() {    # vis 目录 变量名 期望值（"(absent)" = 不存在）
    local v
    v=$($FX vars-get "$1/vars.fd" "$2")
    if [ "$v" = "$3" ]; then echo "  ✓ $2 = $v"; else echo "  ✗ $2 = $v（期望 $3）"; return 1; fi
}

fresh() {   # $1 目录，其余是 mkdisk 参数
    local d=$1
    shift
    rm -rf "$d" && mkdir -p "$d"
    $FX mkdisk --out "$d" "$@" >/dev/null || return 1
    cp "$VARS0" "$d/vars.fd"
}

# s1fresh 目录 第二级选项 [mkdisk 参数…]：s1 布局的测试盘，boot_a / boot_b 的 second 段缺省是本次构建的第二级
# （--second-a / --second-b 另给）。GK3 记录照实机向量是全零（没有记录、没有迁移标记）。选项为空时不写测试条目（gk3-android.conf）。
s1fresh() {
    local d=$1 o=$2
    shift 2
    local so=()
    [ -n "$o" ] && so=(--s1-options "$o")
    fresh "$d" --layout s1 "${so[@]}" "$@"
}

# ---------------------------------------------------------------- 执行端端到端（exec-*）
# 要 FBI_IMG（build/fastboot/fastboot.img，带真 gk3-fastbootd）与 FBI_MODULES（与测试内核同版本的模块，
# initramfs/test/run-tests.sh --prep 取的 build/cache-fbi/modules）；测试内核也必须是 build/cache-fbi/vmlinuz
# （scripts/test-boot.sh 在两样都在时自动这么配）。执行端 = fastboot.img 原样 + 测试 overlay（模块、test-hook），嵌进另编的一份
# 第二级（$S2EXEC / $S2EXECK），放进 boot_a、boot_b 的 second 段。
FBPORT=15554
need_exec() {
    [ -n "${FBI_IMG:-}" ] && [ -s "$FBI_IMG" ] && [ -n "${FBI_MODULES:-}" ] && [ -s "$FBI_MODULES/order" ] && [ -s "$P/exec.initrd" ] \
        || { echo "✗ 缺 FBI_IMG / FBI_MODULES（用 scripts/test-executor.sh 跑，或先 build-fastboot-img.sh + run-tests.sh --prep）"; return 1; }
    [ -s "$S2EXEC" ] && [ -s "$S2EXECK" ] || { echo "✗ 没有带执行端的第二级（$S2EXEC / $S2EXECK，见准备阶段的输出）"; return 1; }
}
t() {   # t 描述 命令…：一条断言
    local d=$1
    shift
    if "$@" >/dev/null 2>&1; then echo "  ✓ $d"; return 0; fi
    echo "  ✗ $d"
    return 1
}
# host_script 目录 片段：宿主侧在"守护进程 ready"时跑的脚本（GK3_ON_N = 第几次 ready）；fb = 带重试连上的 fastboot
host_script() {
    cat > "$1/host.sh" <<EOF
D=$1
fb() { fastboot -s tcp:127.0.0.1:$FBPORT "\$@"; }
# TCP 监听与 "ready" 那一行之间没有先后保证：先等 getvar 通（≤ 20 秒）
i=0; until fb getvar product >/dev/null 2>&1 || [ \$i -ge 40 ]; do sleep 0.5; i=\$((i + 1)); done
$2
EOF
}
# exec_run 场景 目录 允许变的分区 [OneShot 条目]：一次 QEMU 跑完整条路（入口 → 执行端 →（宿主命令）→ … → Android 关机）
exec_run() {
    local name=$1 d=$2 allow=$3 oneshot=${4:-} rc=0 out r on=()
    $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/before.json" || return 1
    $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-before.bin" || return 1
    if [ -n "$oneshot" ]; then
        $FX vars "$d/vars.fd" "$d/vars.fd.new" --oneshot "$oneshot" >/dev/null && mv "$d/vars.fd.new" "$d/vars.fd" || return 1
    fi
    [ -f "$d/host.sh" ] && on=(--net-fwd "$FBPORT" --on "] ready" --run "sh $d/host.sh")
    python3 qemu/qemu_run.py --code "$CODE" --disk "$d/disk.img" --vars "$d/vars.fd" --log "$d/serial.log" \
        --timeout 900 --machine-opts acpi=off "${on[@]}" || rc=1
    python3 - "$d/serial.log" "$d/serial.txt" <<'EOF'
import re, sys
b = open(sys.argv[1], "rb").read()
b = re.sub(rb"\x1b\[[0-9;?]*[A-Za-z]|\x1b\[[0-9;]*\]|\x1b[()][A-Za-z0-9]|\x1b[=>]", b"", b).replace(b"\r", b"")
open(sys.argv[2], "wb").write(b)
EOF
    $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/after.json" || return 1
    $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-after.bin" || return 1
    echo "盘的前后比对（misc 交给 check_misc.py${allow:+；$allow 允许变}）："
    out=$($FX diff "$d/before.json" "$d/after.json" --allow-misc ${allow:+--allow-parts "$allow"} --new-logs-out "$d/newlogs.txt"); r=$?
    printf '%s\n' "$out" | sed 's/^/  /'
    [ $r = 0 ] || rc=1
    # gk3boot 在动作模式下不上屏幕：它那一侧的经过只在 ESP 日志里（每进一次执行端一份）
    : > "$d/gk3boot.txt"
    while read -r nl; do
        [ -n "$nl" ] || continue
        $FX esp-get "$d/disk.img" "$d/manifest.json" "$nl" "$d/log.tmp" && { echo "== $nl"; cat "$d/log.tmp"; } >> "$d/gk3boot.txt"
    done < "$d/newlogs.txt"
    rm -f "$d/log.tmp"
    for f in "$d"/getvar-*.txt "$d"/rb-*.txt "$d"/why.txt; do
        [ -f "$f" ] && { echo "  —— $(basename "$f")"; sed 's/^/     /' "$f" | head -60; }
    done
    MISC_UUID=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["misc_partuuid"])' "$d/manifest.json")
    ESP_UUID=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["esp_partuuid"])' "$d/manifest.json")
    BOOT_VERSION_RE=$(printf '%s' "$BOOT_VERSION" | sed 's/[.+]/\\&/g')
    return $rc
}

# ---------------------------------------------------------------- 两级加载（s1-*）
S1OBS="gk3.observe=1"
# 串口里假第二级的那一行：fake_line 模式 槽 LoaderEntrySelected LoadOptions（FilePath 是第一级给的虚拟路径 \EFI\gk3boot\boot_<槽>）
fake_line() { printf 'GK3-FAKE-S2 %s path="\\EFI\\gk3boot\\boot_%s" entry="%s" load_options="%s"' "$1" "$2" "$3" "$4"; }
# 一次（可能含几次复位的）QEMU：s1_run 场景 目录 序号；用全局数组 Q（qemu_run 额外参数）。盘与变量库接着上一次用。
# 盘的前后比对：misc 交给 check_misc.py，ESP 上只准多出第二级的日志（第一级不写 ESP）；最新的一份日志取到 log-<序号>.txt，
# 去掉转义的串口文字在 serial-<序号>.txt。
s1_run() {
    local name=$1 d=$2 k=$3 rc=0 out r nl
    say "$name #$k"
    $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/before-$k.json" || return 1
    $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-before-$k.bin" || return 1
    python3 qemu/qemu_run.py --code "$CODE" --disk "$d/disk.img" --vars "$d/vars.fd" --log "$d/serial-$k.log" \
        --timeout 900 "${Q[@]}" || rc=1
    $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/after-$k.json" || return 1
    $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-after-$k.bin" || return 1
    echo "盘的前后比对（misc 交给 check_misc.py；第一级不写 ESP）："
    out=$($FX diff "$d/before-$k.json" "$d/after-$k.json" --allow-misc --new-logs-out "$d/newlogs-$k.txt"); r=$?
    printf '%s\n' "$out" | sed 's/^/  /'
    [ $r = 0 ] || rc=1
    rm -f "$d/log-$k.txt"
    nl=$(sort -V "$d/newlogs-$k.txt" | tail -1)
    if [ -n "$nl" ]; then $FX esp-get "$d/disk.img" "$d/manifest.json" "$nl" "$d/log-$k.txt" || rc=1; fi
    python3 - "$d/serial-$k.log" "$d/serial-$k.txt" <<'EOF'
import re, sys
b = open(sys.argv[1], "rb").read()
b = re.sub(rb"\x1b\[[0-9;?]*[A-Za-z]|\x1b\[[0-9;]*\]|\x1b[()][A-Za-z0-9]|\x1b[=>]", b"", b).replace(b"\r", b"")
open(sys.argv[2], "wb").write(b)
EOF
    return $rc
}
# check_boot.py 判一次经第一级启动的 Android：s1_boot 场景 目录 序号 check_boot 参数…
s1_boot() {
    local name=$1 d=$2 k=$3
    shift 3
    python3 qemu/check_boot.py --label "$name#$k" --serial "$d/serial-$k.log" --logfile "$d/log-$k.txt" \
        --manifest "$d/manifest.json" "$@"
}
# s1_nth 目录 序号 第几份 输出：这次 QEMU 里第几份（从 1 数）ESP 日志取出来
s1_nth() { $FX esp-get "$1/disk.img" "$1/manifest.json" "$(sort -V "$1/newlogs-$2.txt" | sed -n "$3p")" "$4"; }
no_fake() { t "串口：没有假第二级起来" sh -c "! grep -q 'GK3-FAKE-S2' '$1'"; }

# boot-corrupt-switch、boot-corrupt-default、visor-oneshot 共用（同一次 QEMU 的两次开机，s1_run 之后）：
# 第 1 次第一级选 _a（已成功，不扣）、从 boot_a 的 second 段加载第二级 → 它发现 boot_a 内容损坏（SHA1(id)）→ 标 _a 不可启动、
# 记 boot_corrupt、写 BCAB 与记录、预置 OneShot = LoaderEntrySelected 后冷复位 → 第 2 次第一级换到 _b → 启动 _b（event=fallback）。
# bc_check 场景 目录 外层给的条目 ID
bc_check() {
    local s=$1 d=$2 id=$3 r=0
    t "两次开机、各留一份日志" test "$(wc -l < "$d/newlogs-1.txt")" = 2 || r=1
    s1_nth "$d" 1 1 "$d/log-1a.txt" || r=1
    t "第 1 次：第一级选 _a（不扣 tries）→ 第二级发现 boot_a 内容错误 → 标 _a 不可启动、记 boot_corrupt、冷复位，由第一级重新选槽" \
        python3 - "$d/log-1a.txt" "$(s1opts "" a boot 0)" "$id" <<'EOF'
import re, sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
assert 'load_options: "%s"' % sys.argv[2] in L, "load_options"
def at(p):
    return next(i for i, x in enumerate(L) if re.match(p, x))
a = at(r"^note: boot_a content error \(boot_a: SHA1\(id\) MISMATCH: .*\): _a marked unbootable, event boot_corrupt \(aux 2\); "
       r"restarting so that the first stage selects the slot again$")
b = at(r"^gk3rec: written \(boot-corrupt\), ")
# 这次开机外层读到 OneShot 就删了：冷复位之前预置，复位后外层仍进这个条目
c = L.index("oneshot: LoaderEntryOneShot=%s (LoaderEntrySelected) written before the restart (read back OK)" % sys.argv[3])
e = at(r"^gk3boot\.result=boot-corrupt ")
assert a < b < c < e, (a, b, c, e)
assert not [x for x in L if x.startswith("misc: wrote") or x.startswith("gk3boot.result=handoff")]
EOF
    [ $? = 0 ] || r=1
    s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --streak 1 \
        --load-options "$(s1opts "" b boot 0)" --decision "boot slot=_b active=_a fallback=1" \
        --bootimg "$P/linux-b.img" --slot b --event fallback \
        --log-has '^note: fallback: active slot _a is not bootable .* -> booting _b; GK3 event fallback recorded$' \
        --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK" || r=1
    # 事件：boot_corrupt（_a，aux 2 = SHA-1，第 1 次）、首跑迁移、回落（_b，aux = active _a，第 2 次）
    python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcab "a=15/0 b=14/1/ok" \
        --rec-streak 1 --rec-flags 0x3 --rec-events 3 --rec-event fallback:b:0 --rec-has-event boot_corrupt:a:2 \
        --rec-has-event migrated:-:1 --s2 last=2 || r=1
    # 第二次开机外层读到 OneShot 就删；_b 已成功，第一级、第二级都不预置
    vis "$d" LoaderEntryOneShot "(absent)" || r=1
    return $r
}

# fail-open 菜单画出之后：屏幕（串口）上 "menu: items" 那一行之后不再有 menu.c 的行，ESP 日志里照样有。
# menu_quiet 串口文字 ESP日志 ESP日志里菜单之后必须有的行（正则）…
menu_quiet() {
    python3 - "$@" <<'EOF'
import re, sys
bad = 0
def ok(c, w):
    global bad
    print("  %s %s" % ("✓" if c else "✗", w))
    bad += not c
def after_items(f):
    L = open(f, encoding="utf-8", errors="replace").read().splitlines()
    i = [k for k, x in enumerate(L) if x.startswith("menu: items ")]
    return L[i[-1] + 1:] if i else None
s, lg = after_items(sys.argv[1]), after_items(sys.argv[2])
ok(s is not None, "屏幕上有 menu: items（画菜单之前那一行）")
leak = [x for x in s or [] if x.startswith("menu: ")]
ok(s is not None and not leak, "菜单画出之后屏幕上没有 menu.c 的行" + ("：%s" % leak if leak else ""))
ok(lg is not None, "ESP 日志里有 menu: items")
for pat in sys.argv[3:]:
    ok(lg is not None and any(re.search(pat, x) for x in lg), "ESP 日志里菜单之后有 /%s/" % pat)
sys.exit(1 if bad else 0)
EOF
}

# visor-*：外层是 Visor（VISOR_EFI = visor_aa64.efi）
visor_ok() {
    [ -n "${VISOR_EFI:-}" ] && [ -s "$VISOR_EFI" ] && return 0
    echo "✗ 没有 VISOR_EFI（Visor 的 visor_aa64.efi）"
    return 1
}
# vfresh 目录 a|b [mkdisk 参数…]：同 s1fresh（boot_x 的 second 段缺省是本次构建的第二级），外层换成 Visor，boot.conf 取安装器
# 写入的 (a) 或 (b)（fixture.py 的 VISOR_CONF）；gk3-android.conf 不带 options（要带用 --android-options）
vfresh() {
    local d=$1 c=$2
    shift 2
    fresh "$d" --layout s1 --visor "$VISOR_EFI" --visor-conf "$c" "$@"
}
# Visor 写在 ESP 上的日志（保留最近 3 次开机）→ 目录/visor-<序号>.log
vlog() { $FX esp-get "$1/disk.img" "$1/manifest.json" EFI/visor/boot.log "$1/visor-$2.log"; }

OBS="gk3.observe=1"
for s in "${SCEN[@]}"; do
    d=$O/$s
    S1=(a boot 0)        # act_run：第一级交来的槽、种类、tried（多数场景是已成功的 _a）
    case $s in
    real)
        say "real：真 gaokun3 boot.img（$(basename "${BOOTIMG:-?}")）→ 决策 / SHA1 / cmdline 与实机对拍 → 交给 zboot stub"
        s1fresh "$d" "$OBS gk3.slot=a" --bootimg "$BOOTIMG" && \
        run_one real "$d" a forced --stop-on "handoff: StartImage" --stop-delay 45 --trace-int "$d/int.log" -- \
            --kind real --bootimg "$BOOTIMG" --slot a --event forced \
            --decision "boot slot=_a active=_a fallback=0" --proc-vector "$PROC_VEC" --int-log "$d/int.log" ;;
    linux-a)
        say "linux-a：通用 arm64 内核经 gk3boot 交接起到 initramfs（DTB 表 / LoadFile2 / LoadOptions）"
        s1fresh "$d" "$OBS" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && \
        run_one linux-a "$d" a boot --machine-opts acpi=off -- \
            --kind linux --bootimg "$P/linux-a.img" --slot a --event none \
            --decision "boot slot=_a active=_a fallback=0" \
            --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" ;;
    linux-b)
        say "linux-b：misc 选 _b（会扣 tries，但观察模式两级都不写）+ 长 cmdline + 旧 slot_suffix"
        s1fresh "$d" "$OBS" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" && \
        run_one linux-b "$d" b boot --machine-opts acpi=off -- \
            --kind linux --bootimg "$P/linux-b.img" --slot b --event none \
            --decision "boot slot=_b active=_b fallback=0" --would-write "_b tries 6 -> 5" \
            --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK" ;;
    force-a)
        say "force-a：同 linux-b 的 misc，gk3.slot=a → 第一级只加载 _a 的第二级（forced，不扣）→ 启动 _a"
        s1fresh "$d" "$OBS gk3.slot=a" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" && \
        run_one force-a "$d" a forced --machine-opts acpi=off -- \
            --kind linux --bootimg "$P/linux-a.img" --slot a --event forced \
            --decision "boot slot=_a active=_b fallback=0" --log-has '^slot: _a \(forced by gk3\.slot; ' \
            --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" ;;
    strictnx)
        say "strictnx：linux-a 换 AAVMF strict-NX 固件"
        s1fresh "$d" "$OBS" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && \
        run_one strictnx "$d" a boot --machine-opts acpi=off --code "$CODE_NX" -- \
            --kind linux --bootimg "$P/linux-a.img" --slot a --event none \
            --decision "boot slot=_a active=_a fallback=0" \
            --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" ;;
    espfull)
        say "espfull：ESP 写满 —— 日志写不进去，照样启动"
        s1fresh "$d" "$OBS" --variant espfull --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && \
        run_one espfull "$d" a boot --machine-opts acpi=off -- \
            --kind linux --espfull --bootimg "$P/linux-a.img" --slot a --event none \
            --decision "boot slot=_a active=_a fallback=0" \
            --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" ;;
    badsha)
        say "badsha：boot_a 的 SHA1(id) 对不上 → fail-open 菜单（menupick=poweroff）→ 由 gk3boot 关机（不写 OneShot、不复位）"
        s1fresh "$d" "$OBS gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --corrupt-a && \
        run_one badsha "$d" a boot -- --kind failopen --stage boot --decision "boot slot=_a active=_a fallback=0" \
            --log-has '^!! FAIL-OPEN at boot: boot_a: SHA1\(id\) MISMATCH' ;;
    miscerr)
        say "miscerr：第一级为 _b 扣 tries、写 BCAB 之后，第二级读 misc 时 EIO（QEMU blkdebug）→ fail-open（menupick=poweroff）"
        say "  → 关机之前撤销第一级预置的 OneShot"
        s1fresh "$d" "gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" && {
            # misc 在 LBA 34–2047，两级都读前 64 KiB（LBA 34–161）。第一级那一次要读得出：注入规则在状态 2 才生效，第一次写盘
            # 把状态从 1 切到 2 —— 这台虚拟机上的第一次写是第一级写 BCAB（misc+0x800 = LBA 38，写后读回也只读这一块）。
            # 注入点选 LBA 154：避开 GPT（0–33）、BCAB 与记录，也避开 PartitionDxe 在 misc 这个子分区上探 MBR / GPT /
            # El Torito / UDF 时读的几处（≤ LBA 106）
            printf '[set-state]\nstate = "1"\nevent = "write_aio"\nnew_state = "2"\n\n[inject-error]\nstate = "2"\nevent = "read_aio"\nerrno = "5"\nsector = "154"\n' \
                > "$d/blkdebug.cfg"
            S1=(b boot 1)
            Q=(--blkdebug "$d/blkdebug.cfg")
            C=(--kind failopen --stage misc --log-has '^!! FAIL-OPEN at misc: read misc \(p[0-9]+, 64 KiB\): ')
            # 只有第一级扣的那一次 tries（6→5）；第二级 fail-open，记录不写
            M=(--bcab "a=14/1/ok b=15/5" --rec-unchanged)
            act_run "$s" "$d" 1; } ;;
    action-normal)
        say "action-normal：动作模式；_a 已成功 → 正常启动；首跑迁移、停用字段清零、last_slot=a；第二次 ESP 零写入"
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --retired-bytes >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 1
               --decision "boot slot=_a active=_a fallback=0"
               --log-has '^dispatch: action=migrate why=none count=0$'
               --log-has '^misc: BCAB not written \(slot already successful\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event migrated:-:1 --rec-retired-zero --s2 last=1)
            act_run "$s" "$d" 1 || r=1
            # Android 开机完成（HAL 清 boot_streak）之后再开一次：已迁移，正常路径 ESP 零写入、屏幕上一行不打
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 >/dev/null || r=1
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 1
               --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-retired-zero --s2-unchanged)
            act_run "$s" "$d" 2 || r=1
            [ $r = 0 ]; } ;;
    action-tries)
        say "action-tries：_b 15/3 未成功，Android 从不标成功 → 第一级扣 3 次、第 4 次落到 _a、第 5 次不重复记"
        s1fresh "$d" "gk3.observe=0" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-try3.bin" && {
            r=0
            Q=(--machine-opts acpi=off)
            for k in 1 2 3; do
                # 第一级扣 tries、写 BCAB（写后读回）、预置 OneShot = LoaderEntrySelected（gk3.s1tried=1）；第二级不再扣、不再写
                S1=(b boot 1)
                C=(--kind linux --bootimg "$P/linux-b.img" --slot b --event none --streak $k
                   --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK")
                # 第 1 次：首跑迁移（留一份日志）；之后正常路径不写 ESP
                if [ $k = 1 ]; then
                    C+=(--decision "boot slot=_b active=_b fallback=0" --log-has '^dispatch: action=migrate '
                        --log-has '^misc: BCAB not written \(the first stage already decremented the tries\)$')
                else C+=(--no-log); fi
                M=(--bcab "a=14/1/ok b=15/$((3 - k))" --rec-streak $k --rec-flags 1 --rec-events 1 --s2 last=2)
                # 中途崩溃或重启都回到这个条目；下一次开机 systemd-boot 读到就删，第一级扣 tries 时再写
                act_run "$s" "$d" $k gk3-s1test.conf || r=1
            done
            S1=(a boot 0)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event fallback --streak 4
               --decision "boot slot=_a active=_b fallback=1"
               --log-has '^note: fallback: active slot _b is not bootable .* -> booting _a; GK3 event fallback recorded$'
               --log-has '^misc: BCAB not written \(slot already successful\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 4 --rec-flags 0x3 --rec-events 2 --rec-event fallback:a:1 --s2 last=1)
            act_run "$s" "$d" 4 || r=1
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event fallback --streak 5
               --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 5 --rec-flags 0x3 --rec-events 2 --rec-event fallback:a:1 --s2 last=1)
            act_run "$s" "$d" 5 || r=1
            [ $r = 0 ]; } ;;
    bcb-present)
        say "bcb-present：BCB = boot-recovery --wipe_data，gk3.dispatch=0 → 照常启动、BCB 原样，同一份 BCB 只记一次"
        s1fresh "$d" "gk3.observe=0 gk3.dispatch=0" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-bcb-wipe.bin" && {
            r=0
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 1
               --log-has '^bcb: kind=wipe command="boot-recovery" args=3$'
               --log-has '^note: bcb: kind=wipe command="boot-recovery" present; dispatch is off: NOT consumed, NOT cleared, booting Android'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 0 --rec-events 1 --rec-event bcb_ignored:-:3 --rec-bcb-seen)
            act_run "$s" "$d" 1 || r=1
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 2
               --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 2 --rec-flags 0 --rec-events 1 --rec-event bcb_ignored:-:3 --rec-bcb-seen)
            act_run "$s" "$d" 2 || r=1
            [ $r = 0 ]; } ;;
    vab-merging)
        say "vab-merging：VAB 合并中、_b 不可启动 → 第一级不回落 _a（merging）→ 第二级要进执行端 why=merging，没有嵌入执行端"
        say "  → fail-open（menupick=poweroff）→ 关机"
        s1fresh "$d" "gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-merging.bin" && {
            S1=(b merging 0)
            Q=()
            C=(--kind failopen --stage decision --decision "merging slot=_b active=_b fallback=0"
               --log-has '^vab: valid merge_status=3 source=_a$'
               --log-has 'merging: the executor \(why=merging\) is unavailable: this second stage was built without the executor \(no FASTBOOT_IMG\)')
            M=(--unchanged)
            act_run "$s" "$d" 1; } ;;
    bcb-dispatch)
        say "bcb-dispatch：gk3.dispatch=1 + 已迁移记录 + wipe，但第二级没有嵌入执行端 → 记日志、照常启动、BCB 原样（不消费）"
        s1fresh "$d" "gk3.dispatch=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-bcb-wipe-migrated.bin" && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 1
               --log-has '^mode: action dispatch=on '
               --log-has '^dispatch: action=executor why=wipe count=1$'
               --log-has '^note: executor \(why=wipe\) unavailable: this second stage was built without the executor \(no FASTBOOT_IMG\) -- booting Android instead \(BCB left as is\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            # 分派计数也不记（用进来之前那份记录）；"看到但没消费"的那份 BCB 照分派关时的规矩记一次 bcb_ignored
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event bcb_ignored:-:3 --rec-bcb-seen --rec-dispatch 0:0
               --s2 last=1)
            act_run "$s" "$d" 1; } ;;
    exec-bootloader)
        say "exec-bootloader（执行端端到端）：BCB=bootonce-bootloader → gk3boot 清 BCB、引导同一个 boot_a 的内核 + 嵌在第二级里的执行端"
        say "  → /init 起 gadget（dummy_udc）+ 真 gk3-fastbootd（TCP）→ 宿主 fastboot getvar all / reboot bootloader → 再进一次 → reboot → Android"
        need_exec && s1fresh "$d" "gk3.dispatch=1 gk3.fbtcp=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-bcb-bootloader-migrated.bin" --second-a "$S2EXEC" --second-b "$S2EXEC" && {
            r=0
            host_script "$d" '
case $GK3_ON_N in
1) fb getvar all > "$D/getvar-1.txt" 2>&1; fb reboot bootloader > "$D/rb-1.txt" 2>&1 ;;
2) fb getvar all > "$D/getvar-2.txt" 2>&1; fb reboot > "$D/rb-2.txt" 2>&1 ;;
esac'
            exec_run "$s" "$d" "" || r=1
            t "两次都由 BCB 分派进执行端（第二次是守护进程 reboot bootloader 写的 BCB）" \
                test "$(grep -c 'note: executor: why=bootloader (from BCB) slot=_a (kernel boot_a)' "$d/gk3boot.txt")" = 2 || r=1
            t "执行端的 cmdline（gk3_cmdline_fastboot：androidboot.* 去掉、gk3.* 追加，带 gk3.esp / gk3.dispatch / gk3.fbtcp）" \
                grep -qE "^executor: kernel boot_a, cmdline\([0-9]+\): console=ttyAMA0 gk3fixture=linux-a panic=10 gk3\.mode=fastboot gk3\.why=bootloader gk3\.slot=a gk3\.bootver=$BOOT_VERSION_RE gk3\.disk=$MISC_UUID gk3\.esp=$ESP_UUID gk3\.dispatch=1 gk3\.fbtcp=1 gk3\.serialno=GK3FIXTURE01\$" "$d/gk3boot.txt" || r=1
            t "  第一次进之前 BCB 先清掉（写后读回）" grep -q 'executor: BCB "bootonce-bootloader" (bootloader) cleared before entering (read back OK)' "$d/gk3boot.txt" || r=1
            t "  两次进之前都预置 LoaderEntryOneShot = LoaderEntrySelected" \
                test "$(grep -c '^oneshot: LoaderEntryOneShot=gk3-s1test\.conf (LoaderEntrySelected) written before the executor (read back OK)$' "$d/gk3boot.txt")" = 2 || r=1
            t "/init 起来了：gadget 0x18d1:0x4ee0 绑上 dummy_udc.0" grep -q 'gadget: bound to UDC dummy_udc.0' "$d/serial.txt" || r=1
            t "守护进程收到的环境 / cmdline：why=bootloader dispatch=1 tcp=1（nosetup）" \
                grep -qE '\[fbd\] .*gk3-fastbootd .* starting: why=bootloader slot=0 .* dispatch=1 usb=1 \(nosetup\) tcp=1' "$d/serial.txt" || r=1
            for k in 1 2; do
                t "#$k getvar all：product gaokun3" grep -q '^(bootloader) product:gaokun3' "$d/getvar-$k.txt" || r=1
                t "#$k getvar all：serialno = SMBIOS序列号（gk3.serialno）" grep -qxF '(bootloader) serialno:GK3FIXTURE01' "$d/getvar-$k.txt" || r=1
                t "#$k getvar all：version-bootloader = 入口版本" grep -qxF "(bootloader) version-bootloader:$BOOT_VERSION" "$d/getvar-$k.txt" || r=1
                t "#$k getvar all：current-slot a、is-userspace yes、gk3-why bootloader、gk3-disk-ok yes" sh -c "
                    grep -q '^(bootloader) current-slot:a' '$d/getvar-$k.txt' && grep -q '^(bootloader) is-userspace:yes' '$d/getvar-$k.txt' &&
                    grep -q '^(bootloader) gk3-why:bootloader' '$d/getvar-$k.txt' && grep -q '^(bootloader) gk3-disk-ok:yes' '$d/getvar-$k.txt'" || r=1
            done
            t "#1 reboot bootloader：守护进程写 BCB，退出码 0 交给 /init 冷重启" sh -c "
                grep -q 'misc: BCB .bootonce-bootloader. (bootloader) written and read back' '$d/serial.txt' &&
                grep -q 'fastbootd: exited rc=0' '$d/serial.txt' &&
                grep -q 'reboot: rebooting to the executor (BCB written, host request)' '$d/serial.txt'" || r=1
            t "#2 fastboot reboot → Android（fake init 跑起来，cmdline 带 androidboot.gk3boot.s1、mode=action 与 executor=1）" sh -c "
                grep -q 'GK3-INIT hello from the fixture initramfs' '$d/serial.txt' &&
                grep -q 'androidboot.slot_suffix=_a' '$d/serial.txt' &&
                grep -qF 'androidboot.gk3boot.s1=$BOOT_VERSION androidboot.gk3boot.mode=action ' '$d/serial.txt' &&
                grep -q 'androidboot.gk3boot.executor=1 ' '$d/serial.txt'" || r=1
            t "QEMU 跑完（Android 关机）而不是超时" grep -q '^# qemu exit=0' "$d/serial.log" || r=1
            echo "misc（开机前 → 全部跑完）："
            python3 qemu/check_misc.py "$d/misc-before.bin" "$d/misc-after.bin" --bcb-cleared --rec-streak 1 \
                --rec-ok-streak 1 --rec-flags 1 --rec-events 0 --rec-dispatch 0:0 --s2 last=1 || r=1
            [ $r = 0 ]; } ;;
    exec-wipe)
        say "exec-wipe（执行端端到端）：BCB=boot-recovery --wipe_data（已迁移）→ 执行端免确认擦 userdata / metadata → 回 Android"
        need_exec && s1fresh "$d" "gk3.dispatch=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-bcb-wipe-migrated.bin" --second-a "$S2EXEC" --second-b "$S2EXEC" && {
            r=0
            $FX part-get "$d/disk.img" "$d/manifest.json" userdata "$d/ud-before.bin"
            exec_run "$s" "$d" "userdata,metadata" || r=1
            t "BCB 分派进执行端 why=wipe（第 1 次），wipe 类 BCB 不先清" sh -c "
                grep -q 'note: executor: why=wipe (from BCB) slot=_a' '$d/gk3boot.txt' &&
                ! grep -q 'executor: BCB .* cleared before entering' '$d/gk3boot.txt'" || r=1
            t "执行端：--wipe-data 免确认成立 → 擦（stdout 原样）" sh -c "
                grep -q 'fastbootd: --wipe-data -> rc=0 User data erased' '$d/serial.txt'" || r=1
            t "执行端擦完直接重启（不等按键）" grep -q 'reboot: user data erased (requested by Android)' "$d/serial.txt" || r=1
            t "回到 Android（fake init）" grep -q 'GK3-INIT hello from the fixture initramfs' "$d/serial.txt" || r=1
            $FX part-get "$d/disk.img" "$d/manifest.json" userdata "$d/ud.bin"
            $FX part-get "$d/disk.img" "$d/manifest.json" metadata "$d/md.bin"
            t "userdata 开头 4 KiB / 1 MiB、末尾 1 MiB 全零；metadata 整块全零" python3 - "$d/ud.bin" "$d/md.bin" "$d/ud-before.bin" <<'EOF'
import sys
ud, md, before = (open(x, "rb").read() for x in sys.argv[1:4])
M = 1 << 20
assert before[:4096] != bytes(4096), "测试盘的 userdata 开头本来就是零？"
assert ud[:4096] == bytes(4096) and ud[:M] == bytes(M) and ud[-M:] == bytes(M), "userdata 没擦干净"
assert md == bytes(len(md)), "metadata 没清零"
EOF
            [ $? = 0 ] || r=1
            echo "misc（开机前 → 全部跑完）："
            # BCB 由执行端擦完才清；回 Android 那次分派计数作废（plan=none）
            python3 qemu/check_misc.py "$d/misc-before.bin" "$d/misc-after.bin" --bcb-cleared --rec-streak 1 \
                --rec-flags 1 --rec-events 0 --rec-dispatch 0:0 --s2 last=1 || r=1
            [ $r = 0 ]; } ;;
    exec-bootloop)
        say "exec-bootloop（执行端端到端）：已确认的 _a 连续 5 次没开机完成 → 执行端菜单 why=bootloop → fastboot reboot → Android"
        need_exec && s1fresh "$d" "gk3.dispatch=1 gk3.fbtcp=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-bootloop.bin" --second-a "$S2EXEC" --second-b "$S2EXEC" && {
            r=0
            host_script "$d" '
[ "$GK3_ON_N" = 1 ] && { fb getvar gk3-why > "$D/why.txt" 2>&1; fb reboot > "$D/rb-1.txt" 2>&1; }'
            exec_run "$s" "$d" "" || r=1
            t "ok_streak 5 ≥ 阈值 → 执行端 why=bootloop" grep -q 'note: executor: why=bootloop slot=_a' "$d/gk3boot.txt" || r=1
            t "getvar gk3-why = bootloop" grep -q 'gk3-why: bootloop' "$d/why.txt" || r=1
            t "回到 Android" grep -q 'GK3-INIT hello from the fixture initramfs' "$d/serial.txt" || r=1
            echo "misc（开机前 → 全部跑完）："
            # 进执行端那次：记 bootloop（aux = 5）、ok_streak 清零、boot_streak 不加；回 Android 那次：boot_streak 5→6、ok_streak 0→1
            python3 qemu/check_misc.py "$d/misc-before.bin" "$d/misc-after.bin" --rec-streak 6 --rec-ok-streak 1 \
                --rec-flags 1 --rec-events 1 --rec-event bootloop:a:5 || r=1
            [ $r = 0 ]; } ;;
    exec-tools)
        say "exec-tools（执行端端到端）：测试条目（gk3.action=fastboot gk3.dispatch=0，经 OneShot）→ 执行端 → reboot → gk3-android.conf"
        need_exec && s1fresh "$d" "gk3.action=fastboot gk3.dispatch=0 gk3.fbtcp=1" --s1-oneshot \
            --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --second-a "$S2EXEC" --second-b "$S2EXEC" && {
            r=0
            host_script "$d" '
[ "$GK3_ON_N" = 1 ] && { fb getvar gk3-why > "$D/why.txt" 2>&1; fb reboot bootloader > "$D/rb-1.txt" 2>&1; }
[ "$GK3_ON_N" = 2 ] && { fb reboot > "$D/rb-2.txt" 2>&1; }'
            exec_run "$s" "$d" "" gk3-s1test.conf || r=1
            t "gk3.action=fastboot → 执行端 why=fastboot（不看分派开关）" grep -q 'note: executor: why=fastboot (gk3.action) slot=_a' "$d/gk3boot.txt" || r=1
            t "专用条目不预置 OneShot（它的 ID 是 gk3-s1test.conf 自己）" \
                grep -q '^oneshot: LoaderEntryOneShot not written before the executor: dedicated entry (gk3.action)$' "$d/gk3boot.txt" || r=1
            t "getvar gk3-why = fastboot" grep -q 'gk3-why: fastboot' "$d/why.txt" || r=1
            t "分派关（gk3.dispatch=0）：reboot bootloader 原地重起，不写 BCB（退出码 11）" sh -c "
                grep -q 'reboot requested: restart (exit code 11 for /init)' '$d/serial.txt' &&
                grep -q 'fastbootd: exited rc=11' '$d/serial.txt'" || r=1
            t "第二次 reboot → systemd-boot 默认条目 gk3-android.conf → 第一级 → 第二级 → Android" sh -c "
                grep -q 'GK3-INIT hello from the fixture initramfs' '$d/serial.txt' &&
                grep -qF 'androidboot.gk3boot.s1=$BOOT_VERSION androidboot.gk3boot.mode=action ' '$d/serial.txt' &&
                ! grep -q 'GK3-FAKE-ANDROID booted' '$d/serial.txt'" || r=1
            echo "misc（开机前 → 全部跑完）："
            # 执行端那次不计 boot_streak；回 Android 那次（gk3-android.conf，分派缺省开）做首跑迁移
            python3 qemu/check_misc.py "$d/misc-before.bin" "$d/misc-after.bin" --rec-streak 1 --rec-flags 1 \
                --rec-events 1 --rec-event migrated:-:1 --s2 last=1 || r=1
            [ $r = 0 ]; } ;;
    exec-other-systems)
        say "exec-other-systems（执行端端到端）：执行端主菜单 Other systems → LoaderConfigTimeoutOneShot=menu-force → 重启 → systemd-boot 停在菜单上"
        need_exec && s1fresh "$d" "gk3.action=menu gk3.dispatch=0" --s1-oneshot \
            --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --second-a "$S2EXECK" --second-b "$S2EXECK" && {
            r=0
            $FX vars "$d/vars.fd" "$d/vars.fd.new" --oneshot gk3-s1test.conf >/dev/null && mv "$d/vars.fd.new" "$d/vars.fd" || r=1
            $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-before.bin" || r=1
            # 复位后 systemd-boot 的菜单不倒计时，不会自己结束：看到菜单后再等 20 秒
            python3 qemu/qemu_run.py --code "$CODE" --disk "$d/disk.img" --vars "$d/vars.fd" --log "$d/serial.log" \
                --timeout 900 --machine-opts acpi=off --stop-on "Reboot Into Firmware Interface" --stop-delay 20 || r=1
            python3 - "$d/serial.log" "$d/serial.txt" <<'EOF'
import re, sys
b = open(sys.argv[1], "rb").read()
b = re.sub(rb"\x1b\[[0-9;?]*[A-Za-z]|\x1b\[[0-9;]*\]|\x1b[()][A-Za-z0-9]|\x1b[=>]", b"", b).replace(b"\r", b"")
open(sys.argv[2], "wb").write(b)
EOF
            $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-after.bin" || r=1
            : > "$d/gk3boot.txt"
            $FX esp-get "$d/disk.img" "$d/manifest.json" "EFI/gk3boot/log/boot-0.txt" "$d/gk3boot.txt" || r=1
            t "第二级：gk3.action=menu → 执行端 why=menu；专用条目不预置 OneShot" sh -c "
                grep -q 'note: executor: why=menu (gk3.action) slot=_a' '$d/gk3boot.txt' &&
                grep -q '^oneshot: LoaderEntryOneShot not written before the executor: dedicated entry (gk3.action)\$' '$d/gk3boot.txt'" || r=1
            t "执行端：efivarfs 挂上了，外层有 CONFIG_TIMEOUT_ONE_SHOT ⇒ 列出 Other systems" sh -c "
                grep -q '\[gk3-fbi\] efivarfs: mounted' '$d/serial.txt' &&
                grep -q '\[gk3-fbi\] bli: features=0x[0-9a-f]* selected=gk3-s1test.conf -> Other systems listed' '$d/serial.txt'" || r=1
            t "选 Other systems → gk3-fastbootd --loader-menu 写好变量（退出码 0）→ 重启" sh -c "
                grep -q '\[gk3-fbi\] menu: page=main action=other' '$d/serial.txt' &&
                grep -q '\[gk3-fbi\] fastbootd: --loader-menu -> rc=0 Boot manager menu requested' '$d/serial.txt' &&
                grep -q '\[gk3-fbi\] reboot: user chose Other systems' '$d/serial.txt'" || r=1
            t "复位后 systemd-boot 画了菜单、没有倒计时（变量 menu-force）" python3 - "$d/serial.txt" <<'EOF'
import sys
s = open(sys.argv[1], "rb").read().decode("utf-8", "replace")
parts = s.split("BdsDxe: loading Boot0001")
assert len(parts) == 3, "固件加载外层 %d 次（期望 2 次）" % (len(parts) - 1)
after = parts[2].split("# STOPPED")[0]
assert "Reboot Into Firmware Interface" in after, "菜单没画出来"
assert "Boot in" not in after, "还在倒计时"
EOF
            [ $? = 0 ] || r=1
            vis "$d" LoaderConfigTimeoutOneShot "(absent)" || r=1    # systemd-boot 读到后就删
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            # 执行端只读了 misc：BCB、BCAB 都不动；gk3.action 的那一次不计 boot_streak（实机向量里没有 GK3 记录，第二级进执行端
            # 之前写下一份空记录）
            python3 qemu/check_misc.py "$d/misc-before.bin" "$d/misc-after.bin" --rec-streak 0 --rec-flags 0 --rec-events 0 \
                --rec-dispatch 0:0 || r=1
            [ $r = 0 ]; } ;;
    exec-missing)
        say "exec-missing：BCB=bootonce-bootloader（已迁移）但第二级没有嵌入执行端 → 照常启动 Android，BCB 不消费"
        s1fresh "$d" "gk3.dispatch=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-bcb-bootloader-migrated.bin" && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 1
               --log-has '^note: executor \(why=bootloader\) unavailable: this second stage was built without the executor \(no FASTBOOT_IMG\) -- booting Android instead \(BCB left as is\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event bcb_ignored:-:1 --rec-bcb-seen --rec-dispatch 0:0
               --s2 last=1)
            act_run "$s" "$d" 1; } ;;
    hint-last-slot|hint-nos2)
        if [ "$s" = hint-last-slot ]; then
            say "hint-last-slot：BCAB 的 CRC 坏了、记录的 last_slot = b → 第一级按提示槽 _b（bcab_invalid）→ 启动 _b、不写 BCAB"
            sb=(); S1=(b bcab_invalid 0); x=b; how="hint _b"
        else
            say "hint-nos2：BCAB 的 CRC 坏了、记录的 last_slot = b，但 boot_b 没有 second 段 → 第一级改加载 _a 的第二级"
            say "  （gk3.s1slot=a，bcab_invalid，不能写 BCAB 也就不标）→ 第二级启动 _a、不写 BCAB"
            sb=(--second-b none); S1=(a bcab_invalid 0); x=a; how="the first stage's slot _a"
        fi
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-bcab-bad.bin" "${sb[@]}" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-last b >/dev/null && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-$x.img" --slot $x --event bcab_invalid --streak 1
               --decision "bcab_invalid slot=_$x active=_$x fallback=0"
               --log-has '^hint: _b \(last_slot\)$'
               --log-has "^note: bcab invalid \(.*\): booting $how without writing misc"
               --dt-marker "gk3boot-dtb-$x-$RUN" --initrd-marker "$IMARK")
            # BCAB 逐字节不变（check_misc 不给 --bcab）；last_slot 记下这次启动的槽
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event migrated:-:1 --s2 last=$([ $x = a ] && echo 1 || echo 2))
            act_run "$s" "$d" 1; } ;;
    boot-corrupt-switch|boot-corrupt-default)
        say "$s：第一级加载 boot_a 的第二级 → 它发现 boot_a 内容损坏（SHA1(id)）→ 标 _a 不可启动、记 boot_corrupt、"
        say "  预置 OneShot、冷复位 → 第一级换到 _b → 启动 _b（同一次 QEMU 里两次开机）"
        win=()
        [ "$s" = boot-corrupt-default ] && win=(--windows) && \
            say "  外层的默认项是 Windows（LoaderEntryDefault=auto-windows），第一次开机经 HAL 关机钩子写的 OneShot 进来"
        s1fresh "$d" "" "${win[@]}" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-both-ok.bin" \
            --corrupt-a && {
            r=0
            if [ "$s" = boot-corrupt-default ]; then
                $FX vars "$d/vars.fd" "$d/vars.fd.new" --set LoaderEntryDefault=auto-windows --oneshot gk3-android.conf \
                    >/dev/null && mv "$d/vars.fd.new" "$d/vars.fd" || r=1
            fi
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            bc_check "$s" "$d" gk3-android.conf || r=1
            if [ "$s" = boot-corrupt-default ]; then
                t "Windows 一次也没启动（复位后仍经 gk3-android.conf）" sh -c "! grep -q 'GK3-FAKE-WINDOWS' '$d/serial-1.txt'" || r=1
                vis "$d" LoaderEntryDefault auto-windows || r=1
            fi
            [ $r = 0 ]; } ;;
    boot-ioerr)
        say "boot-ioerr：boot_a 整份读出 EIO（blkdebug）→ 不标不可启动、不换槽 → fail-open；misc 逐字节不变"
        s1fresh "$d" "gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-both-ok.bin" && {
            # boot_a 在 LBA 681984 起（fixture.py 的 LAYOUT）；注入点在内核段里（分区内 LBA 8000），避开 PartitionDxe
            # 在分区开头探分区表的几处；头（前 4 KiB）照常读得到
            ba=$(python3 -c 'import json,sys;print(next(p["first"] for p in json.load(open(sys.argv[1]))["parts"] if p["name"]=="boot_a"))' "$d/manifest.json")
            printf '[inject-error]\nevent = "read_aio"\nerrno = "5"\nsector = "%d"\n' $((ba + 8000)) > "$d/blkdebug.cfg"
            Q=(--blkdebug "$d/blkdebug.cfg")
            C=(--kind failopen --stage boot --decision "boot slot=_a active=_a fallback=0"
               --log-has '^!! FAIL-OPEN at boot: read boot_a \([0-9]+ bytes\): .* \(read error: slot _a NOT marked unbootable\)$')
            M=(--unchanged)
            act_run "$s" "$d" 1; } ;;
    rab-normal)
        say "rab-normal：boot_a是recovery-as-boot结构、BCB空 → 正常启动，cmdline带androidboot.force_normal_boot=1"
        s1fresh "$d" "" --boot-a "$P/linux-a-rab.img" --boot-b "$P/linux-b.img" && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a-rab.img" --slot a --event none --streak 1
               --force-normal-boot --log-has '^dispatch: action=migrate ' --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event migrated:-:1 --s2 last=1)
            act_run "$s" "$d" 1; } ;;
    rab-recovery)
        say "rab-recovery：wipe BCB + boot_a带recovery → 3次交给recovery（BCB留着）→ 第4次recovery_loop → 清掉之后正常启动"
        s1fresh "$d" "gk3.dispatch=1" --boot-a "$P/linux-a-rab.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-bcb-wipe-migrated.bin" && {
            r=0
            Q=(--machine-opts acpi=off)
            for k in 1 2 3; do
                C=(--kind linux --bootimg "$P/linux-a-rab.img" --slot a --event recovery
                   --log-has "^dispatch: action=recovery why=wipe count=$k\$"
                   --log-has '^ramdisk: boot_a gzip: first_stage_ramdisk/ yes, system/bin/recovery yes \[[0-9.]+ ms\]$'
                   --log-has "^note: recovery: BCB \"boot-recovery\" \(wipe\) -> boot_a's recovery, entry $k of 3; BCB left for the recovery; "
                   --log-has '^oneshot: LoaderEntryOneShot=gk3-s1test\.conf \(LoaderEntrySelected\) written before the recovery \(read back OK\)$'
                   --log-has '^gk3boot: booting boot_a \(recovery\) via LoadImage '
                   --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
                # BCB、BCAB原样（check_misc的缺省），boot_streak不加，只有分派计数（why 3 = wipe）
                M=(--rec-streak 0 --rec-flags 1 --rec-events 0 --rec-dispatch 3:$k)
                # 交给recovery之前预置OneShot = LoaderEntrySelected（README §5.7）；下一次开机systemd-boot读到就删
                act_run "$s" "$d" $k gk3-s1test.conf || r=1
            done
            C=(--kind linux --bootimg "$P/linux-a-rab.img" --slot a --event recovery_loop --streak 1 --force-normal-boot
               --log-has '^dispatch: action=recovery_loop why=wipe count=4 clear_bcb_first$'
               --log-has '^note: recovery_loop: the same BCB "boot-recovery" \(wipe\) went to the recovery 3 times without being cleared and the executor is unavailable \(this second stage was built without the executor \(no FASTBOOT_IMG\)\): cleared it, event recovery_loop, booting Android$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
            # 执行端不可用（第二级没有嵌入）：入口自己清BCB、记recovery_loop（slot a、aux 3 = wipe）、计数清零
            M=(--bcb-cleared --rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event recovery_loop:a:3 --rec-dispatch 0:0)
            act_run "$s" "$d" 4 || r=1
            # 再写同一份BCB（同一个摘要）：计数已清零 ⇒ 从1数起，又交给recovery（HAL开机完成会清boot_streak）
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 --bcb-wipe >/dev/null || r=1
            C=(--kind linux --bootimg "$P/linux-a-rab.img" --slot a --event recovery
               --log-has '^dispatch: action=recovery why=wipe count=1$'
               --log-has '^oneshot: LoaderEntryOneShot=gk3-s1test\.conf \(LoaderEntrySelected\) written before the recovery '
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
            M=(--rec-streak 0 --rec-flags 1 --rec-dispatch 3:1)
            act_run "$s" "$d" 5 gk3-s1test.conf || r=1
            # 冒充recovery做完：清BCB
            $FX misc-set "$d/disk.img" "$d/manifest.json" --clear-bcb >/dev/null || r=1
            C=(--kind linux --bootimg "$P/linux-a-rab.img" --slot a --event none --streak 1
               --force-normal-boot --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
            M=(--rec-streak 1 --rec-flags 1 --rec-dispatch 0:0)
            act_run "$s" "$d" 6 || r=1
            [ $r = 0 ]; } ;;
    migrate)
        say "migrate（首跑迁移）：分派开、记录没有迁移标记、BCB 里有一份存量 wipe → 只清不执行、置标记、照常启动"
        s1fresh "$d" "gk3.dispatch=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-bcb-wipe.bin" && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event bcb_dropped --streak 1
               --log-has '^dispatch: action=migrate why=wipe count=0$'
               --log-has '^note: migration: first run with dispatch on; existing BCB "boot-recovery" \(wipe\) cleared, NOT executed; marker set \(dispatch_ver 1\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--bcb-cleared --rec-streak 1 --rec-flags 1 --rec-events 2 --rec-event bcb_dropped:-:3 --rec-dispatch 0:0
               --s2 last=1)
            act_run "$s" "$d" 1; } ;;
    menu-poweroff)
        say "menu-poweroff：启动菜单选关机 → 什么都不启动"
        s1fresh "$d" "gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && {
            r=0
            $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-before-1.bin" || r=1
            python3 qemu/qemu_run.py --code "$CODE" --disk "$d/disk.img" --vars "$d/vars.fd" --log "$d/serial-1.log" \
                --timeout 600 || r=1
            $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-after-1.bin" || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-' '$d/serial-1.log'" || r=1
            t "QEMU 是入口关的机（不是超时）" grep -q '^# qemu exit=0' "$d/serial-1.log" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    menu-other)
        say "menu-other：menupick=other → LoaderConfigTimeoutOneShot=menu-force → 冷复位 → systemd-boot 停在菜单上、不倒计时"
        s1fresh "$d" "gk3.menupick=other" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && {
            r=0
            # 复位后菜单不倒计时，不会自己结束：看到菜单后再等 20 秒
            Q=(--stop-on "Reboot Into Firmware Interface" --stop-delay 20)
            s1_run "$s" "$d" 1 || r=1
            t "复位了一次（固件两次加载外层）" test "$(grep -c 'BdsDxe: loading Boot0001' "$d/serial-1.txt")" = 2 || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-' '$d/serial-1.txt'" || r=1
            t "没有新的 ESP 日志（用户选的项，不是异常）" test ! -s "$d/newlogs-1.txt" || r=1
            t "复位后 systemd-boot 画了菜单、没有倒计时（变量 menu-force）" python3 - "$d/serial-1.txt" <<'EOF'
import sys
s = open(sys.argv[1], "rb").read().decode("utf-8", "replace")
after = s.split("BdsDxe: loading Boot0001")[2].split("# STOPPED")[0]
assert "Android (test options)" in after and "Reboot Into Firmware Interface" in after, "菜单没画出来"
assert "Boot in" not in after, "还在倒计时"
EOF
            [ $? = 0 ] || r=1
            vis "$d" LoaderConfigTimeoutOneShot "(absent)" || r=1    # systemd-boot 读到后就删（boot.c 的 config_load_defaults）
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    menu-recovery)
        say "menu-recovery：boot_a 是 recovery-as-boot 结构，menupick=recovery → 不加 force_normal_boot 启动 boot_a；misc 不变"
        s1fresh "$d" "gk3.menupick=recovery" --boot-a "$P/linux-a-rab.img" --boot-b "$P/linux-b.img" && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a-rab.img" --slot a --event menu-recovery
               --log-has '^menu: items android recovery other poweroff '
               --log-has '^menu: gk3\.menupick=recovery$'
               --log-has "^note: menu: recovery -> boot_a's recovery; BCB / tries / streak untouched$"
               --log-has '^oneshot: LoaderEntryOneShot=gk3-s1test\.conf \(LoaderEntrySelected\) written before the recovery \(read back OK\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
            M=(--unchanged)
            act_run "$s" "$d" 1 gk3-s1test.conf; } ;;
    menu-fastboot)
        say "menu-fastboot：boot_a 的第二级嵌入了执行端（测试 initramfs），menupick=fastboot → 执行端（why=fastboot）；预置 OneShot；"
        say "  misc 不变"
        s1fresh "$d" "gk3.menupick=fastboot" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --second-a "$S2EXE" && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            t "ESP 日志：第二级带执行端，菜单项里有刷机模式，menupick=fastboot" sh -c "
                grep -q '^menu: items android fastboot other poweroff ' '$d/log-1.txt' &&
                grep -q '^menu: gk3\.menupick=fastboot\$' '$d/log-1.txt' &&
                grep -q '^executor: embedded fastboot.img, [0-9]* bytes\$' '$d/log-1.txt'" || r=1
            t "ESP 日志：进执行端 why=fastboot，不扣 tries、不计 boot_streak" \
                grep -q '^note: executor: why=fastboot slot=_a (kernel boot_a); tries NOT decremented, boot_streak NOT counted$' "$d/log-1.txt" || r=1
            t "ESP 日志：交接之前 LoaderEntryOneShot = LoaderEntrySelected，之后才交接" python3 - "$d/log-1.txt" <<'EOF'
import sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
a = L.index("oneshot: LoaderEntryOneShot=gk3-s1test.conf (LoaderEntrySelected) written before the executor (read back OK)")
b = next(i for i, x in enumerate(L) if x.startswith("gk3boot: booting the executor (why=fastboot) with boot_a's kernel via LoadImage "))
assert a < b, (a, b)
EOF
            [ $? = 0 ] || r=1
            t "执行端起来了：boot_a 的内核与 dtb + 嵌在第二级里的执行端（initrd 标记），执行端的 cmdline" \
                python3 - "$d/serial-1.txt" "$IMARK_EXE" "gk3boot-dtb-a-$RUN" <<'EOF'
import sys
S = [x.strip() for x in open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()]
assert "GK3-INIT initrd_marker=" + sys.argv[2] in S, "initrd 不是嵌在第二级里的执行端"
assert "GK3-INIT dt_marker=" + sys.argv[3] in S, "dtb 不是 boot_a 的"
cl = [x for x in S if x.startswith("GK3-INIT cmdline=")]
assert len(cl) == 1, cl
c = cl[0][len("GK3-INIT cmdline="):].split()
assert {"gk3.mode=fastboot", "gk3.why=fastboot", "gk3.slot=a"} <= set(c), c
assert not [x for x in c if x.startswith("androidboot.")], c
EOF
            [ $? = 0 ] || r=1
            t "QEMU 跑完（测试 initramfs 关机）而不是超时" grep -q '^# qemu exit=0' "$d/serial-1.log" || r=1
            vis "$d" LoaderEntryOneShot gk3-s1test.conf || r=1
            # 菜单里选的刷机模式：不碰 BCB、不扣 tries、不计 boot_streak。实机向量里没有 GK3 记录，进执行端之前写下一份空记录
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 0 --rec-flags 0 \
                --rec-events 0 --rec-dispatch 0:0 || r=1
            [ $r = 0 ]; } ;;
    menu-fastboot-none)
        say "menu-fastboot-none：第二级没有嵌入执行端，menupick=fastboot → 菜单里没有刷机模式，按启动 Android 处理"
        s1fresh "$d" "gk3.menupick=fastboot" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 1
               --log-has '^menu: items android other poweroff '
               --log-has '^menu: gk3\.menupick=fastboot \(not available: start Android\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event migrated:-:1 --s2 last=1)
            act_run "$s" "$d" 1; } ;;
    failopen-menu)
        say "failopen-menu：两个 boot_x 都损坏、没有执行端 → 第二级先后标 _a、_b 不可启动、冷复位 → 第一级 noslot →"
        say "  fail-open 菜单（menupick=poweroff）→ 关机；不再复位、不写 OneShot"
        s1fresh "$d" "gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-both-ok.bin" \
            --corrupt-a --corrupt-b && {
            r=0
            Q=()
            s1_run "$s" "$d" 1 || r=1
            t "三次开机、各留一份日志" test "$(wc -l < "$d/newlogs-1.txt")" = 3 || r=1
            s1_nth "$d" 1 1 "$d/log-1a.txt" || r=1
            s1_nth "$d" 1 2 "$d/log-1b.txt" || r=1
            t "第 1 次：第一级选 _a → boot_a 内容错误 → 标 _a 不可启动、冷复位" sh -c "
                grep -qxF 'load_options: \"$(s1opts "gk3.menupick=poweroff" a boot 0)\"' '$d/log-1a.txt' &&
                grep -q '^note: boot_a content error .*: _a marked unbootable, event boot_corrupt (aux 2); restarting so that the first stage selects the slot again\$' '$d/log-1a.txt'" || r=1
            t "第 2 次：第一级换到 _b → boot_b 内容错误 → 标 _b 不可启动、冷复位" sh -c "
                grep -qxF 'load_options: \"$(s1opts "gk3.menupick=poweroff" b boot 0)\"' '$d/log-1b.txt' &&
                grep -q '^note: boot_b content error .*: _b marked unbootable, event boot_corrupt (aux 2); restarting so that the first stage selects the slot again\$' '$d/log-1b.txt'" || r=1
            # 第 3 次：两槽都不可启动，第一级按 noslot 加载 active 槽 _a 的第二级（不扣、不标）；它要进执行端，没有嵌入 → fail-open
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind failopen --stage decision --mode action \
                --load-options "$(s1opts "gk3.menupick=poweroff" a noslot 0)" --decision "noslot slot=_a active=_a fallback=0" \
                --log-has '^!! FAIL-OPEN at decision: noslot: the executor \(why=noslot\) is unavailable: this second stage was built without the executor' \
                --log-has '^menu: items android other poweroff ' || r=1
            # 第 2 次开机预置的 OneShot 由外层在第 3 次开机时删掉；第 3 次没有再写
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcab "a=15/0 b=14/0" --rec-streak 0 \
                --rec-flags 0 --rec-events 2 --rec-has-event boot_corrupt:a:2 --rec-event boot_corrupt:b:2 || r=1
            [ $r = 0 ]; } ;;
    menu-fox|menu-fox-absent)
        if [ "$s" = menu-fox ]; then
            say "menu-fox：EFI/gk3recovery/ramdisk.img 在，menupick=fox → boot_a 的内核 + 这一份 initrd；misc 不变"
        else
            say "menu-fox-absent：没有 EFI/gk3recovery/ramdisk.img，menupick=fox → 不可用，按启动 Android 处理"
        fi
        s1fresh "$d" "gk3.menupick=fox" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && {
            Q=(--machine-opts acpi=off)
            if [ "$s" = menu-fox ]; then
                $FX esp-put "$d/disk.img" "$d/manifest.json" EFI/gk3recovery/ramdisk.img --file "$P/initramfs-fox.cpio.gz" \
                    >/dev/null || false
                C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event fox
                   --log-has '^menu: items android fox other poweroff '
                   --log-has "^note: menu: third-party recovery -> EFI/gk3recovery/ramdisk.img with boot_a's kernel; "
                   --log-has '^fox: initrd EFI/gk3recovery/ramdisk.img [0-9]+ bytes '
                   --log-has '^oneshot: LoaderEntryOneShot=gk3-s1test\.conf \(LoaderEntrySelected\) written before the third-party recovery \(read back OK\)$'
                   --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_FOX")
                M=(--unchanged)
                OS=gk3-s1test.conf
            else
                C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 1
                   --log-has '^menu: items android other poweroff '
                   --log-has '^menu: gk3\.menupick=fox \(not available: start Android\)$'
                   --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
                M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event migrated:-:1 --s2 last=1)
                OS="(absent)"
            fi
            act_run "$s" "$d" 1 "$OS"; } ;;
    failopen-idle)
        say "failopen-idle：fail-open 不给 menupick → 300 秒没有输入 → 由 gk3boot 关机"
        s1fresh "$d" "$OBS" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --corrupt-a && {
            r=0
            Q=()
            s1_run "$s" "$d" 1 || r=1
            t "fail-open 之后 300 秒没有输入，由 gk3boot 关机" sh -c "
                grep -q '^!! FAIL-OPEN at boot: ' '$d/serial-1.txt' &&
                grep -q '^gk3boot.result=poweroff (fail-open: no input for 300 s) ' '$d/serial-1.txt' &&
                grep -q '^# qemu exit=0 ' '$d/serial-1.txt'" || r=1
            menu_quiet "$d/serial-1.txt" "$d/log-1.txt" '^menu: keys released after [0-9]+ ms$' '^menu: no input for 300 s$' || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-' '$d/serial-1.txt'" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    failopen-keys)
        say "failopen-keys：fail-open 菜单画出来（不给 menupick）→ 串口敲 上、回车 选关机；菜单画出之后的日志只进 ESP 日志"
        s1fresh "$d" "$OBS" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --corrupt-a && {
            r=0
            # "menu: items" 在画菜单之前打出；之后还要启动触摸、等按键松开、清空 ConIn 才接受输入：5 秒后再敲。
            # 按键没生效时菜单要等 300 秒才关机，这里 120 秒就算超时
            Q=(--inject-on "menu: items " --inject $'\e[A\r' --inject-delay 5 --timeout 120)
            s1_run "$s" "$d" 1 || r=1
            t "fail-open 菜单里按键选了关机（上 = 绕到最后一项），由 gk3boot 关机" sh -c "
                grep -q '^!! FAIL-OPEN at boot: ' '$d/serial-1.txt' &&
                grep -q '^fail-open: picked poweroff\$' '$d/serial-1.txt' &&
                grep -q '^gk3boot.result=poweroff (fail-open: power off) ' '$d/serial-1.txt' &&
                grep -q '^# qemu exit=0 ' '$d/serial-1.txt'" || r=1
            menu_quiet "$d/serial-1.txt" "$d/log-1.txt" '^menu: no touch AbsolutePointer$' \
                '^menu: keys released after [0-9]+ ms$' '^menu: picked poweroff$' || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-' '$d/serial-1.txt'" || r=1
            t "这次运行没有预置 OneShot，关机时也不碰它（ESP 日志里没有 oneshot: 行）" sh -c "! grep -q '^oneshot: ' '$d/log-1.txt'" || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    failopen-handoff)
        say "failopen-handoff：BCB=bootonce-bootloader → 预置 OneShot → 交给执行端失败（内核以 MZ 开头但不是 PE）→ fail-open"
        say "  → 串口按键选关机 → 关机之前撤销这次预置的 OneShot"
        { printf 'MZ'; head -c 65536 /dev/zero; } > "$P/notpe.bin"
        $FX mkbootimg --kernel "$P/notpe.bin" --ramdisk "$P/initramfs.cpio.gz" --dtb "$P/dtb-a.dtb" --cmdline "$CL_A" \
            --name notpe --out "$P/notpe.img" >/dev/null && \
        s1fresh "$d" "gk3.dispatch=1" --boot-a "$P/notpe.img" --boot-b "$P/notpe.img" \
            --misc "$P/misc-bcb-bootloader-migrated.bin" --second-a "$S2EXE" --second-b "$S2EXE" && {
            r=0
            # 按键菜单不弹（QEMU 里没有 PMIC，也不给 menupick）：第一个菜单就是 fail-open 菜单。敲键的时机同 failopen-keys
            Q=(--inject-on "menu: items " --inject $'\e[A\r' --inject-delay 5 --timeout 120)
            s1_run "$s" "$d" 1 || r=1
            t "ESP 日志：预置 OneShot → 交接失败 → fail-open → 选关机 → 撤销 OneShot → 关机，依次出现" \
                python3 - "$d/log-1.txt" <<'EOF'
import sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
def at(p):
    return next(i for i, x in enumerate(L) if x.startswith(p))
a = L.index("oneshot: LoaderEntryOneShot=gk3-s1test.conf (LoaderEntrySelected) written before the executor (read back OK)")
b = at("!! FAIL-OPEN at handoff: executor LoadImage: ")
c = L.index("fail-open: picked poweroff")
e = L.index("oneshot: LoaderEntryOneShot=gk3-s1test.conf (written in this run) deleted before power off")
f = at("gk3boot.result=poweroff (fail-open: power off) ")
assert a < b < c < e < f, (a, b, c, e, f)
EOF
            [ $? = 0 ] || r=1
            t "QEMU 是 gk3boot 关的机（不是超时）" grep -q '^# qemu exit=0 ' "$d/serial-1.txt" || r=1
            t "动作模式：fail-open 菜单选定之后不再往屏幕上打字（ESP 日志里照样有）" \
                sh -c "! grep -q '^fail-open: picked\|^gk3boot.result=poweroff' '$d/serial-1.txt'" || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-' '$d/serial-1.txt'" || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            # 进执行端之前清掉 BCB、记下分派（why=bootloader，第 1 次），之后交接失败；不扣 tries、不计 boot_streak
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcb-cleared --rec-streak 0 \
                --rec-flags 1 --rec-events 0 --rec-dispatch 1:1 || r=1
            [ $r = 0 ]; } ;;
    s1-boot)
        say "s1-boot：_a 已成功 → 第一级从 boot_a 的 second 段加载带执行端的第二级（不扣、不写 misc）→ 动作模式启动 Android；"
        say "  版本块不变"
        # second 段同发布的构建：第二级嵌入了执行端（这里是测试 initramfs）。last_slot 事先就是 a：第二级照样写它，版本块应逐字节不变
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --second-a "$S2EXE" --second-b "$S2EXE" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-last a >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            # 分派缺省开、记录没有迁移标记：首跑迁移（留一份日志）
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --streak 1 \
                --load-options "$(s1opts "" a boot 0)" --decision "boot slot=_a active=_a fallback=0" \
                --log-has '^dispatch: action=migrate ' --log-has '^misc: BCAB not written \(slot already successful\)$' \
                --bootimg "$P/linux-a.img" --slot a --event none --executor \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            # BCAB 逐字节不变（不给 --bcab）：第一级与第二级都没写
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 1 --rec-flags 1 \
                --rec-events 1 --rec-event migrated:-:1 --s2-unchanged --s2 last=1 || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            [ $r = 0 ]; } ;;
    s1-options)
        say "s1-options：测试条目带 gk3.slot=b 与过时的 gk3.s1* / gk3.ver / gk3.trial → 过时的词被去掉、gk3.slot=b 原样转交 →"
        say "  第一级只加载 _b 的第二级（forced）"
        stale="gk3.s1=0.3.9 gk3.s1abi=1 gk3.s1slot=a gk3.s1sel=boot gk3.s1tried=1 gk3.s1bad=a6 gk3.ver=0.3.9 gk3.trial=1 gk3.s1why=no_cur"
        s1fresh "$d" "gk3.slot=b $stale $S1OBS" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode observe \
                --bootimg "$P/linux-b.img" --slot b --event forced --decision "boot slot=_b active=_a fallback=0" \
                --load-options "$(s1opts "gk3.slot=b $S1OBS" b forced 0)" \
                --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    s1-tried)
        say "s1-tried：_b 15/6 未成功、BCB 为空 → 第一级扣到 5（只扣一次）、写 BCAB、预置 OneShot；第二级不写 BCAB、不再预置"
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --streak 1 \
                --load-options "$(s1opts "" b boot 1)" --decision "boot slot=_b active=_b fallback=0" \
                --log-has '^dispatch: action=migrate ' \
                --log-has '^misc: BCAB not written \(the first stage already decremented the tries\)$' \
                --bootimg "$P/linux-b.img" --slot b --event none \
                --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK" || r=1
            t "第二级没有再写 LoaderEntryOneShot（第一级写的那一份还在）" \
                sh -c "! grep -q '^oneshot: LoaderEntryOneShot=.* written before ' '$d/log-1.txt'" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcab "a=14/1/ok b=15/5" \
                --rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event migrated:-:1 --s2 last=2 || r=1
            vis "$d" LoaderEntryOneShot gk3-android.conf || r=1
            [ $r = 0 ]; } ;;
    s1-bcb)
        say "s1-bcb：_b 15/6 未成功 + BCB：#1 存量 wipe BCB → 第一级不扣；第二级首跑迁移清掉 BCB、启动 Android，由它扣 6→5；"
        say "  #2 wipe BCB、boot_b 带 recovery → 交给 recovery，第一级、第二级都不扣"
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b-rab.img" --misc "$P/misc-b-active.bin" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --bcb-wipe >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            S1=(b boot 0)
            C=(--kind linux --bootimg "$P/linux-b-rab.img" --slot b --event bcb_dropped --streak 1 --force-normal-boot
               --decision "boot slot=_b active=_b fallback=0"
               --log-has '^note: migration: first run with dispatch on; existing BCB "boot-recovery" \(wipe\) cleared, NOT executed; '
               --log-has '^misc: wrote \+0x800: _b tries 6 -> 5 \(read back OK, crc OK; '
               --log-has '^oneshot: LoaderEntryOneShot=gk3-android\.conf \(LoaderEntrySelected\) written before the rest of this boot \(the slot is still being verified\) \(read back OK\)$'
               --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK_RAB")
            M=(--bcb-cleared --bcab "a=14/1/ok b=15/5" --rec-streak 1 --rec-flags 1 --rec-events 2 --rec-event bcb_dropped:-:3
               --s2 last=2)
            act_run "$s" "$d" 1 gk3-android.conf || r=1
            # HAL 开机完成清 boot_streak；之后又写一份 wipe BCB（已迁移）：boot_b 带 recovery → 交给它，BCAB 一个字节不动
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 --bcb-wipe >/dev/null || r=1
            C=(--kind linux --bootimg "$P/linux-b-rab.img" --slot b --event recovery
               --log-has '^dispatch: action=recovery why=wipe count=1$'
               --log-has "^note: recovery: BCB \"boot-recovery\" \(wipe\) -> boot_b's recovery, entry 1 of 3; BCB left for the recovery; tries NOT decremented, boot_streak NOT counted$"
               --log-has '^oneshot: LoaderEntryOneShot=gk3-android\.conf \(LoaderEntrySelected\) written before the recovery \(read back OK\)$'
               --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK_RAB")
            M=(--rec-streak 0 --rec-flags 1 --rec-dispatch 3:1)
            act_run "$s" "$d" 2 gk3-android.conf || r=1
            [ $r = 0 ]; } ;;
    s1-nos2|s1-abi1)
        if [ "$s" = s1-nos2 ]; then
            say "s1-nos2：active 槽 _b（15/6 未成功）的镜像没有 second 段 → 第一级标 _b 不可启动、启动 _a；第二级记 boot_corrupt 与回落"
            sb=none
        else
            say "s1-abi1：同 s1-nos2，但 _b 的 second 段是标记写着 s1abi=1 的假第二级 → 同样拒绝，它一次也没起来"
            sb=$P/fake-s2-abi1.efi
        fi
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" --second-b "$sb" && {
            r=0
            # 第一级先选 _b、读它的 second 段就不合格：还没扣 tries 就标不可启动（tries 0），换到 _a（已成功，不扣）
            S1=(a boot 0 b6)
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event fallback --streak 1
               --decision "boot slot=_a active=_b fallback=1"
               --log-has '^note: s1: the first stage refused boot_b \(no-gk3boot, aux 6\) and marked it unbootable$'
               --log-has '^note: fallback: active slot _b is not bootable .* -> booting _a; GK3 event fallback recorded$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            # 事件：boot_corrupt（_b，aux 6，第二级按 gk3.s1bad 补记）、首跑迁移、回落（_a，aux = active _b）
            M=(--bcab "a=14/1/ok b=15/0" --rec-streak 1 --rec-flags 0x3 --rec-events 3 --rec-has-event boot_corrupt:b:6
               --rec-has-event migrated:-:1 --rec-event fallback:a:1 --s2 last=1)
            act_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.log" || r=1
            [ $r = 0 ]; } ;;
    s1-s2-return)
        say "s1-s2-return：_b 15/6 未成功、second 段是立即返回的假第二级 → 第一级扣 tries、加载它、它返回 → 标 _b 不可启动"
        say "  （aux 8）→ 启动 _a"
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" --second-b return && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            t "串口：第一级为 _b 扣过 tries（gk3.s1tried=1），从 boot_b 的 second 段加载假第二级，它返回了" \
                grep -qF "$(fake_line return b gk3-android.conf "$(s1opts "" b boot 1)")" "$d/serial-1.txt" || r=1
            t "假第二级只起了一次" test "$(grep -c 'GK3-FAKE-S2 [a-z]* path=' "$d/serial-1.txt")" = 1 || r=1
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --streak 1 \
                --load-options "$(s1opts "" a boot 0 b8)" --decision "boot slot=_a active=_b fallback=1" \
                --log-has '^note: s1: the first stage refused boot_b \(returned, aux 8\) and marked it unbootable$' \
                --bootimg "$P/linux-a.img" --slot a --event fallback \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcab "a=14/1/ok b=15/0" \
                --rec-streak 1 --rec-flags 0x3 --rec-events 3 --rec-has-event boot_corrupt:b:8 --rec-has-event migrated:-:1 \
                --rec-event fallback:a:1 --s2 last=1 || r=1
            # 第一级为 _b 扣 tries 时预置的 OneShot 在 _b 的第二级返回后撤销；第二轮启动的 _a 已成功，不再预置
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            [ $r = 0 ]; } ;;
    s1-merging-other)
        say "s1-merging-other：VAB 合并中、active 槽 _b 的镜像没有 second 段 → 第一级不标不扣（merging），改加载 boot_a 的"
        say "  第二级（打印 FilePath 的假第二级）→ gk3.s1slot=b gk3.s1sel=merging，虚拟路径是 boot_a"
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-merging.bin" \
            --second-a print --second-b none && {
            r=0
            Q=()
            s1_run "$s" "$d" 1 || r=1
            t "串口：第一级从 boot_a 的 second 段加载，交来 gk3.s1slot=b gk3.s1sel=merging" \
                grep -qF "$(fake_line print a gk3-android.conf "$(s1opts "" b merging 0)")" "$d/serial-1.txt" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    s1-s2-reset)
        say "s1-s2-reset：_b 15/3、second 段是立即冷复位的假第二级、外层的默认项是 Windows → 第 1–3 次开机第一级各扣 1、"
        say "  预置 OneShot（复位后外层仍进 gk3-android.conf）→ 第 4 次 tries 用完，落到 _a；Windows 一次也没启动"
        s1fresh "$d" "" --windows --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-try3.bin" \
            --second-b reset && \
            $FX vars "$d/vars.fd" "$d/vars.fd.new" --set LoaderEntryDefault=auto-windows --oneshot gk3-android.conf \
                >/dev/null && mv "$d/vars.fd.new" "$d/vars.fd" && {
            r=0
            Q=(--machine-opts acpi=off)
            # 第 1–4 次开机在同一次 QEMU 里（假第二级冷复位 = 真复位）
            s1_run "$s" "$d" 1 || r=1
            t "第 1–3 次开机：第一级为 _b 扣 tries（gk3.s1tried=1）、加载 boot_b 的假第二级，共 3 次" \
                test "$(grep -cF "$(fake_line reset b gk3-android.conf "$(s1opts "" b boot 1)")" "$d/serial-1.txt")" = 3 || r=1
            t "假第二级一共只起了 3 次" test "$(grep -c 'GK3-FAKE-S2 [a-z]* path=' "$d/serial-1.txt")" = 3 || r=1
            t "Windows 一次也没启动（每次复位前第一级都预置了 OneShot）" sh -c "! grep -q 'GK3-FAKE-WINDOWS' '$d/serial-1.txt'" || r=1
            # 第 4 次：_b tries 0、未成功 = 不可启动，第一级落到 _a（不扣、不预置）；第一级没有拒绝 _b，没有 gk3.s1bad
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --streak 1 \
                --load-options "$(s1opts "" a boot 0)" --decision "boot slot=_a active=_b fallback=1" \
                --log-has '^note: fallback: active slot _b is not bootable .* -> booting _a; GK3 event fallback recorded$' \
                --bootimg "$P/linux-a.img" --slot a --event fallback \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcab "a=14/1/ok b=15/0" \
                --rec-streak 1 --rec-flags 0x3 --rec-events 2 --rec-has-event migrated:-:1 --rec-event fallback:a:1 \
                --s2 last=1 || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            vis "$d" LoaderEntryDefault auto-windows || r=1
            [ $r = 0 ]; } ;;
    s1-record-newer)
        say "s1-record-newer：记录的版本号是 2（以后的格式）→ 第二级不重建、不写；misc 逐字节不变"
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --rec-version 2 >/dev/null && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 1
               --log-has '^note: gk3rec: the record at 8 KiB is a newer format \(version 2\): not rebuilt, not written in this boot$'
               --log-has '^gk3rec: NOT written \(android\): the record is a newer format$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--unchanged)
            act_run "$s" "$d" 1; } ;;
    s1-none)
        say "s1-none：两槽都没有 second 段 → 第一级标 _a 不可启动、两槽都试过 → 终止路径：写 LoaderConfigTimeoutOneShot=menu-force"
        say "  → 冷复位 → systemd-boot 停在菜单上"
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --second-a none --second-b none && {
            r=0
            # 第一级等 10 秒再复位；复位后菜单不倒计时，不会自己结束：看到那一行后再等 30 秒
            Q=(--stop-on "Restarting into the boot menu in 10 s" --stop-delay 30)
            s1_run "$s" "$d" 1 || r=1
            # 实机向量：_a 15/1/已成功、_b 14/0 不可启动。第一轮选 _a，没有 second 段 → 标不可启动；第二轮两槽都不可启动（noslot），
            # 先 active 槽 _a、再 _b，都没有第二级
            t "第一级说了没有可用的第二级，逐行列出试过的槽与原因" python3 - "$d/serial-1.txt" <<'EOF'
import sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
i = L.index("gk3boot: no usable gk3boot second stage in boot_a or boot_b")
want = ["  _a: boot_a: no gk3boot in the second section (0 bytes): marked unbootable",
        "  _a: boot_a: no gk3boot in the second section (0 bytes)",
        "  _b: boot_b: no gk3boot in the second section (0 bytes)",
        "Restarting into the boot menu in 10 s"]
assert L[i + 1:i + 5] == want, L[i + 1:i + 5]
EOF
            [ $? = 0 ] || r=1
            t "第一级只跑了一次（复位后外层没有再启动它）" \
                test "$(grep -c 'gk3boot: no usable gk3boot second stage' "$d/serial-1.txt")" = 1 || r=1
            t "之后什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE' '$d/serial-1.txt'" || r=1
            t "复位后 systemd-boot 画了菜单、没有倒计时（变量 menu-force）" python3 - "$d/serial-1.txt" <<'EOF'
import sys
s = open(sys.argv[1], "rb").read().decode("utf-8", "replace")
after = s.split("Restarting into the boot menu in 10 s")[1].split("# STOPPED")[0]
assert "Android" in after, "菜单没画出来"
assert "Boot in" not in after, "还在倒计时"
EOF
            [ $? = 0 ] || r=1
            vis "$d" LoaderConfigTimeoutOneShot "(absent)" || r=1    # systemd-boot 读到后就删（boot.c 的 config_load_defaults）
            # 终止路径写下 _a 的不可启动标记（BCAB）；第一级不写 GK3 记录
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcab "a=15/0 b=14/0" --rec-unchanged || r=1
            [ $r = 0 ]; } ;;
    s1-longopts)
        say "s1-longopts：_b 15/6 未成功、条目的 options 900 多个字符，交给第二级的 LoadOptions 放不下 → 与槽无关：第一级"
        say "  不标任何一槽、还回为 _b 扣的那一次、撤销 OneShot，走终止路径；misc 逐字节不变"
        s1fresh "$d" "gk3.dispatch=1 gk3.pad=$(printf 'x%.0s' $(seq 1 940))" --boot-a "$P/linux-a.img" \
            --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" && {
            r=0
            Q=(--stop-on "Restarting into the boot menu in 10 s" --stop-delay 30)
            s1_run "$s" "$d" 1 || r=1
            t "终止路径：只列出第一级自己的原因（options 太长），没有哪一槽被试过、被标记" python3 - "$d/serial-1.txt" "$BOOT_VERSION" <<'EOF'
import re, sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
i = L.index("gk3boot: no usable gk3boot second stage in boot_a or boot_b")
assert re.fullmatch(r"  first stage %s: entry options too long \(\d+ chars\)" % re.escape(sys.argv[2]), L[i + 1]), L[i + 1]
assert L[i + 2] == "Restarting into the boot menu in 10 s", L[i + 2]
EOF
            [ $? = 0 ] || r=1
            t "第一级只跑了一次" test "$(grep -c 'gk3boot: no usable gk3boot second stage' "$d/serial-1.txt")" = 1 || r=1
            t "第二级一次也没起来（没有 ESP 日志），之后什么都没启动" sh -c "
                test ! -s '$d/newlogs-1.txt' && ! grep -q 'GK3-INIT hello\|GK3-FAKE' '$d/serial-1.txt'" || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            vis "$d" LoaderConfigTimeoutOneShot "(absent)" || r=1    # 复位后 systemd-boot 读到就删
            # 第一级为 _b 扣到 5、写回，失败后还回 6、在终止路径写回：BCAB 逐字节回到原样
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    s1-tab)
        say "s1-tab：条目的 options 以制表符分隔（gk3.dispatch=1<TAB>gk3.observe=1）、_b 15/6 未成功 → 第一级同样看到"
        say "  gk3.observe=1，不扣 tries；第二级收到以空格相连的词，观察模式；misc 逐字节不变"
        s1fresh "$d" "gk3.dispatch=1"$'\t'"gk3.observe=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-b-active.bin" && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            t "测试条目里确实是制表符" sh -c "$FX esp-get '$d/disk.img' '$d/manifest.json' loader/entries/gk3-s1test.conf '$d/entry.conf' &&
                grep -qP '^options +gk3\.dispatch=1\tgk3\.observe=1\$' '$d/entry.conf'" || r=1
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode observe \
                --load-options "$(s1opts "gk3.dispatch=1 gk3.observe=1" b boot 0)" \
                --decision "boot slot=_b active=_b fallback=0" --would-write "_b tries 6 -> 5" \
                --bootimg "$P/linux-b.img" --slot b --event none \
                --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            [ $r = 0 ]; } ;;
    s1-badopt)
        say "s1-badopt：_b 15/6 未成功、条目带 gk3.observe=2 → 第一级按没给处理、扣到 5、预置 OneShot；第二级先接手这份 OneShot"
        say "  再检查选项 → fail-open → 串口按键选关机 → 关机之前撤销它"
        s1fresh "$d" "gk3.observe=2" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" && {
            r=0
            # gk3.menupick 排在 gk3.observe 之后检查，读不到：fail-open 菜单画出来，敲键的时机同 failopen-keys
            Q=(--inject-on "menu: items " --inject $'\e[A\r' --inject-delay 5 --timeout 120)
            s1_run "$s" "$d" 1 || r=1
            t "ESP 日志：接手第一级的 OneShot → 选项不合法 fail-open → 选关机 → 撤销 OneShot → 关机，依次出现" \
                python3 - "$d/log-1.txt" "$(s1opts "gk3.observe=2" b boot 1)" <<'EOF'
import sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
def at(p):
    return next(i for i, x in enumerate(L) if x.startswith(p))
assert 'load_options: "%s"' % sys.argv[2] in L, "load_options"
a = L.index("oneshot: LoaderEntryOneShot=gk3-s1test.conf written by the first stage (the slot is still being verified)")
b = L.index("!! FAIL-OPEN at options: gk3.observe=2 is not 0|1")
c = L.index("fail-open: picked poweroff")
e = L.index("oneshot: LoaderEntryOneShot=gk3-s1test.conf (written in this run) deleted before power off")
f = at("gk3boot.result=poweroff (fail-open: power off) ")
assert a < b < c < e < f, (a, b, c, e, f)
EOF
            [ $? = 0 ] || r=1
            t "QEMU 是 gk3boot 关的机（不是超时）" grep -q '^# qemu exit=0 ' "$d/serial-1.txt" || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-' '$d/serial-1.txt'" || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            # 第一级扣的那一次留着（fail-open，不是按键菜单里的选择）；第二级在读 misc 之前就 fail-open，记录不写
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcab "a=14/1/ok b=15/5" \
                --rec-unchanged || r=1
            [ $r = 0 ]; } ;;
    s1-bad-poweroff)
        say "s1-bad-poweroff：active 槽 _b 的镜像没有 second 段 → 第一级标 _b 不可启动（gk3.s1bad=b6）、加载 _a 的第二级；"
        say "  menupick=poweroff → 关机之前照样把 boot_corrupt 写进 GK3 记录，boot_streak 不动"
        s1fresh "$d" "gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-b-active.bin" --second-b none && {
            r=0
            Q=()
            s1_run "$s" "$d" 1 || r=1
            t "QEMU 是 gk3boot 关的机（不是超时）" grep -q '^# qemu exit=0' "$d/serial-1.txt" || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-' '$d/serial-1.txt'" || r=1
            t "ESP 日志：第一级交来 gk3.s1bad=b6 → 菜单选关机 → 写记录 → 关机" python3 - "$d/log-1.txt" \
                "$(s1opts "gk3.menupick=poweroff" a boot 0 b6)" <<'EOF'
import sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
def at(p):
    return next(i for i, x in enumerate(L) if x.startswith(p))
assert 'load_options: "%s"' % sys.argv[2] in L, "load_options"
a = L.index("note: s1: the first stage refused boot_b (no-gk3boot, aux 6) and marked it unbootable")
b = L.index("menu: gk3.menupick=poweroff")
c = at("gk3rec: written (menu-poweroff), boot_streak=0 ")
f = at("gk3boot.result=poweroff (menu: power off) ")
assert a < b < c < f, (a, b, c, f)
EOF
            [ $? = 0 ] || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            # 记录原先全零：新建一份 v1 记录，只多这一条事件，不置迁移标记、不计 boot_streak
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcab "a=14/1/ok b=15/0" \
                --rec-streak 0 --rec-flags 0 --rec-events 1 --rec-event boot_corrupt:b:6 || r=1
            [ $r = 0 ]; } ;;
    s1-bad-fox)
        say "s1-bad-fox：第三方 Recovery 条目（gk3.initrd=），active 槽 _b 的镜像没有 second 段 → 第一级标 _b 不可启动、加载 _a"
        say "  的第二级 → 用 boot_a 的内核启动 ESP 上的 ramdisk；交接之前照样把 boot_corrupt 写进 GK3 记录"
        s1fresh "$d" "gk3.initrd=EFI/gk3recovery/ramdisk.img" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-b-active.bin" --second-b none && \
            $FX esp-put "$d/disk.img" "$d/manifest.json" EFI/gk3recovery/ramdisk.img --file "$P/initramfs-fox.cpio.gz" \
                >/dev/null && {
            Q=(--machine-opts acpi=off)
            S1=(a boot 0 b6)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event fox
               --decision "boot slot=_a active=_b fallback=1"
               --log-has '^note: s1: the first stage refused boot_b \(no-gk3boot, aux 6\) and marked it unbootable$'
               --log-has '^gk3rec: written \(fox\), boot_streak=0 '
               --log-has '^oneshot: LoaderEntryOneShot not written before the third-party recovery: dedicated entry \(gk3\.initrd\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_FOX")
            M=(--bcab "a=14/1/ok b=15/0" --rec-streak 0 --rec-flags 0 --rec-events 1 --rec-event boot_corrupt:b:6)
            act_run "$s" "$d" 1; } ;;
    s1-bad-failopen)
        say "s1-bad-failopen：active 槽 _b 的镜像没有 second 段 → 第一级标 _b 不可启动、加载 _a 的第二级；条目带 gk3.action=fastboot，"
        say "  第二级没有嵌入执行端 → fail-open（menupick=poweroff）→ 关机；fail-open 时照样把 boot_corrupt 写进 GK3 记录"
        s1fresh "$d" "gk3.action=fastboot gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-b-active.bin" --second-b none && {
            r=0
            Q=()
            s1_run "$s" "$d" 1 || r=1
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind failopen --stage executor --mode action \
                --load-options "$(s1opts "gk3.action=fastboot gk3.menupick=poweroff" a boot 0 b6)" \
                --decision "boot slot=_a active=_b fallback=1" \
                --log-has '^note: s1: the first stage refused boot_b \(no-gk3boot, aux 6\) and marked it unbootable$' \
                --log-has '^gk3rec: written \(fail-open\), boot_streak=0 ok_streak=0 flags=0x0 \(read back OK\)$' || r=1
            t "ESP 日志：fail-open → 写记录 → 菜单选关机，依次出现；记录只写了一次" python3 - "$d/log-1.txt" <<'EOF'
import sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
def at(p):
    return next(i for i, x in enumerate(L) if x.startswith(p))
a = at("!! FAIL-OPEN at executor: ")
b = at("gk3rec: written (fail-open), ")
c = L.index("fail-open: gk3.menupick=poweroff")
assert a < b < c, (a, b, c)
assert len([x for x in L if x.startswith("gk3rec: written")]) == 1
EOF
            [ $? = 0 ] || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcab "a=14/1/ok b=15/0" \
                --rec-streak 0 --rec-flags 0 --rec-events 1 --rec-event boot_corrupt:b:6 || r=1
            [ $r = 0 ]; } ;;
    s1-refund-recovery)
        say "s1-refund-recovery：_b 15/6 未成功、boot_b 带 recovery，menupick=recovery → 第一级扣到 5、预置 OneShot；第二级交给"
        say "  recovery 之前把这一次还回去（6），misc 逐字节不变"
        s1fresh "$d" "gk3.menupick=recovery" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b-rab.img" \
            --misc "$P/misc-b-active.bin" && {
            Q=(--machine-opts acpi=off)
            S1=(b boot 1)
            C=(--kind linux --bootimg "$P/linux-b-rab.img" --slot b --event menu-recovery
               --decision "boot slot=_b active=_b fallback=0"
               --log-has '^menu: gk3\.menupick=recovery$'
               --log-has '^note: misc: wrote \+0x800: _b tries 5 -> 6, the try the first stage spent refunded \(menu: recovery; read back OK, crc OK; '
               --log-has "^note: menu: recovery -> boot_b's recovery; BCB / streak untouched, the first stage's try refunded$"
               --log-has '^oneshot: LoaderEntryOneShot=gk3-s1test\.conf \(LoaderEntrySelected\) already written in this run, not written again before the recovery$'
               --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK_RAB")
            # 第一级写 15/5、第二级写回 15/6：BCAB 逐字节回到原样；记录不写（没有 gk3.s1bad）
            M=(--unchanged)
            act_run "$s" "$d" 1 gk3-s1test.conf; } ;;
    s1-refund-poweroff)
        say "s1-refund-poweroff：_b 15/6 未成功，menupick=poweroff → 第一级扣到 5、预置 OneShot；第二级关机之前还回去（6）、"
        say "  撤销 OneShot；misc 逐字节不变"
        s1fresh "$d" "gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-b-active.bin" && {
            r=0
            Q=()
            s1_run "$s" "$d" 1 || r=1
            t "QEMU 是 gk3boot 关的机（不是超时）" grep -q '^# qemu exit=0' "$d/serial-1.txt" || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-' '$d/serial-1.txt'" || r=1
            t "ESP 日志：第一级扣过 → 菜单选关机 → 还回去 → 撤销 OneShot → 关机，依次出现" \
                python3 - "$d/log-1.txt" "$(s1opts "gk3.menupick=poweroff" b boot 1)" <<'EOF'
import sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
def at(p):
    return next(i for i, x in enumerate(L) if x.startswith(p))
assert 'load_options: "%s"' % sys.argv[2] in L, "load_options"
a = L.index("oneshot: LoaderEntryOneShot=gk3-s1test.conf written by the first stage (the slot is still being verified)")
b = L.index("menu: gk3.menupick=poweroff")
c = at("note: misc: wrote +0x800: _b tries 5 -> 6, the try the first stage spent refunded (menu: power off; read back OK, crc OK; ")
e = L.index("oneshot: LoaderEntryOneShot=gk3-s1test.conf (written in this run) deleted before power off")
f = at("gk3boot.result=poweroff (menu: power off) ")
assert a < b < c < e < f, (a, b, c, e, f)
assert not [x for x in L if x.startswith("!! ")], "日志里有错误行"
EOF
            [ $? = 0 ] || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    visor-boot)
        say "visor-boot：外层 Visor，boot.conf (b)（只有 Android）→ 不出菜单 → gk3-android → 第一级 → 第二级 → Android；"
        say "  #2 boot_a 的 second 段换成打印 LoaderEntrySelected 的假第二级 → 条目 ID 是 gk3-android"
        # last_slot 事先就是 a：第二级照样写它，版本块应逐字节不变（同 s1-boot）
        visor_ok && vfresh "$d" b --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-last a >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --streak 1 \
                --load-options "$(s1opts "" a boot 0)" --log-has '^dispatch: action=migrate ' \
                --bootimg "$P/linux-a.img" --slot a --event none \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 1 --rec-flags 1 \
                --rec-events 1 --rec-event migrated:-:1 --s2-unchanged --s2 last=1 || r=1
            vlog "$d" 1 && python3 qemu/check_visor.py "$d/visor-1.log" 1 '1+^config: default=gk3-android is entry 0$' \
                '1+^main: autoboot - skipping menu, booting directly$' '1-^main: entering menu loop' \
                '1+^boot: is_pe=1 size=[0-9]+ kernel=\\EFI\\gk3boot\\gk3boot\.efi$' || r=1
            # #2：gk3-fake-s2-print.efi 打印 FilePath、LoaderEntrySelected 与收到的 LoadOptions 后关机
            $FX second-set "$d/disk.img" "$d/manifest.json" a print >/dev/null || r=1
            Q=()
            s1_run "$s" "$d" 2 || r=1
            t "#2 Visor 写的 LoaderEntrySelected 是 gk3-android；第一级从 boot_a 的 second 段加载，交来的 LoadOptions 同 #1" \
                grep -qF "$(fake_line print a gk3-android "$(s1opts "" a boot 0)")" "$d/serial-2.txt" || r=1
            python3 qemu/check_misc.py "$d/misc-before-2.bin" "$d/misc-after-2.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    visor-oneshot)
        say "visor-oneshot：外层 Visor，boot.conf (a)（有 Windows，autoboot=0），默认项设成 Windows，HAL 关机钩子写了 OneShot=gk3-android"
        say "  → 不出菜单启动 Android；第二级发现 boot_a 内容损坏 → 标不可启动、预置 OneShot、复位 → 仍不出菜单"
        say "  启动 gk3-android → 第一级换到 _b"
        visor_ok && vfresh "$d" a --windows --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-both-ok.bin" --corrupt-a && \
            $FX vars "$d/vars.fd" "$d/vars.fd.new" --set LoaderEntryDefault=windows-boot-manager --oneshot gk3-android \
                >/dev/null && mv "$d/vars.fd.new" "$d/vars.fd" && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            bc_check "$s" "$d" gk3-android || r=1
            t "Windows 一次也没启动" sh -c "! grep -q 'GK3-FAKE-WINDOWS' '$d/serial-1.txt'" || r=1
            vlog "$d" 1 && python3 qemu/check_visor.py "$d/visor-1.log" 2 \
                '1+^loader: LoaderEntryDefault preselected an entry$' \
                '1+^loader: LoaderEntryOneShot selected an entry for this boot$' \
                '1+^main: autoboot - skipping menu, booting directly$' '1-^main: entering menu loop' \
                '2+^loader: LoaderEntryOneShot selected an entry for this boot$' \
                '2+^main: autoboot - skipping menu, booting directly$' '2-^main: entering menu loop' || r=1
            vis "$d" LoaderEntryDefault windows-boot-manager || r=1
            [ $r = 0 ]; } ;;
    visor-menu-force)
        say "visor-menu-force：外层 Visor，boot.conf (a)；两槽都没有 second 段 → 第一级写 LoaderConfigTimeoutOneShot=menu-force →"
        say "  复位 → Visor 显示菜单、不倒计时，什么都不启动"
        visor_ok && vfresh "$d" a --windows --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --second-a none --second-b none && {
            r=0
            # 第一次开机 Visor 按 (a) 倒计时 5 秒后启动 gk3-android；第一级 10 秒后复位；复位后 Visor 的菜单不往串口打字、
            # 也不会自己结束：看到第一级那一行之后再等 30 秒
            Q=(--stop-on "Restarting into the boot menu in 10 s" --stop-delay 30)
            s1_run "$s" "$d" 1 || r=1
            t "第一级说了没有可用的第二级、写了变量、10 秒后复位" sh -c "
                grep -qxF 'gk3boot: no usable gk3boot second stage in boot_a or boot_b' '$d/serial-1.txt' &&
                grep -q '^Restarting into the boot menu in 10 s' '$d/serial-1.txt'" || r=1
            t "第一级只跑了一次（复位后 Visor 没有再启动它）" \
                test "$(grep -c 'gk3boot: no usable gk3boot second stage' "$d/serial-1.txt")" = 1 || r=1
            # Visor 缺省不往串口打启动检查点（checkpoints=0），复位按固件加载外层的次数数；Visor 两次启动看下面的 boot.log
            t "复位后固件又加载了一次外层" test "$(grep -c 'BdsDxe: loading Boot0001 "' "$d/serial-1.txt")" = 2 || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE' '$d/serial-1.txt'" || r=1
            vlog "$d" 1 && python3 qemu/check_visor.py "$d/visor-1.log" 2 \
                '1+^main: entering menu loop$' '1+^main: menu closed$' \
                '2+^loader: LoaderConfigTimeoutOneShot applied - showing the menu$' '2+^main: entering menu loop$' \
                '2-^main: menu closed' '2-^main: booting entry' || r=1
            vis "$d" LoaderConfigTimeoutOneShot "(absent)" || r=1    # Visor 读到就删
            # 终止路径写下 _a 的不可启动标记（BCAB）；第一级不写 GK3 记录
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcab "a=15/0 b=14/0" --rec-unchanged || r=1
            [ $r = 0 ]; } ;;
    visor-other)
        say "visor-other：外层 Visor，boot.conf (b)（autoboot=1），gk3-android.conf 带 gk3.menupick=other → 第二级写"
        say "  LoaderConfigTimeoutOneShot=menu-force → 复位 → Visor 显示菜单、不倒计时"
        visor_ok && vfresh "$d" b --android-options "gk3.menupick=other" \
            --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && {
            r=0
            # 第二级在动作模式下不往串口打字，Visor 的菜单与启动检查点也不打（checkpoints 缺省 0）：固件第二次加载外层后再等 20 秒
            Q=(--stop-on "BdsDxe: loading Boot0001" --stop-count 2 --stop-delay 20)
            s1_run "$s" "$d" 1 || r=1
            # 带上后面的引号：qemu_run.py 停机时写的 "# STOPPED … after 'BdsDxe: loading Boot0001'" 不算
            t "复位了一次（固件两次加载外层，Visor 两次启动看下面的 boot.log）" test "$(grep -c 'BdsDxe: loading Boot0001 "' "$d/serial-1.txt")" = 2 || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-' '$d/serial-1.txt'" || r=1
            t "没有新的 ESP 日志（用户选的项，不是异常）" test ! -s "$d/newlogs-1.txt" || r=1
            vlog "$d" 1 && python3 qemu/check_visor.py "$d/visor-1.log" 2 \
                '1+^main: autoboot - skipping menu, booting directly$' \
                '2+^loader: LoaderConfigTimeoutOneShot applied - showing the menu$' '2+^main: entering menu loop$' \
                '2-^main: menu closed' '2-^main: booting entry' || r=1
            vis "$d" LoaderConfigTimeoutOneShot "(absent)" || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    *) echo "✗ 不认识的场景 $s"; false ;;
    esac
    r=$?
    RESULTS+=("$s=$([ $r = 0 ] && echo PASS || echo FAIL)")
done

echo
echo "══ 汇总：${RESULTS[*]}"
echo "   测试内核：$(cat "$C/vmlinuz.version" 2>/dev/null)"
echo "   gk3boot：build/efi/gk3boot.efi  $(sha256sum build/efi/gk3boot.efi | cut -d' ' -f1)"
echo "   第一级：build/efi/gk3boot-stage1.efi  $(sha256sum build/efi/gk3boot-stage1.efi | cut -d' ' -f1)"
echo "   带执行端的第二级（测试 initramfs）：$S2EXE  $(sha256sum "$S2EXE" | cut -d' ' -f1)"
echo "   串口与日志：build/qemu-boot/<场景>/serial[-<次>].log、boot-0.txt / log-<次>.txt"
case " ${RESULTS[*]} " in *=FAIL*) exit 1 ;; esac
exit 0
