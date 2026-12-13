#!/usr/bin/env bash
# gk3boot 的 QEMU 测试（容器内；宿主上用 scripts/test-boot.sh 一键跑）：第一级 efi/stage1/stage1.c + 第二级 efi/boot/gk3boot.c。
#
#   bash qemu/run-boot-tests.sh [real linux-a … action-normal action-tries …]   默认全跑（没有真 boot.img 时跳过 real）
#
# 环境：BOOT_VERSION（gk3boot 版本串）、BOOTIMG（真 gaokun3 boot.img，可无）、GK3_TEST_KERNEL（通用 arm64 vmlinuz，可无 →
#       qemu/fetch-test-kernel.sh 从 Debian 取一份进 build/cache/）、GK3_LEGACY_EFI（v0.3.0 发布版的 gk3boot.efi）、
#       VISOR_EFI（Visor 的 visor_aa64.efi，可无；给了才跑 visor-*）
#
# 测试盘的 ESP 是 s1 布局（fixture.py mkdisk --layout s1，规格 12.1）：外层 systemd-boot（loader.conf timeout 0）→ 条目 →
# 第一级 \EFI\gk3boot\gk3boot.efi → 版本目录 \EFI\gk3boot\$BOOT_VERSION\ 里本次构建的第二级。GK3 记录里的版本块
# cur_ver = $BOOT_VERSION（同安装器初始化的样子）、指针文件 current 也指向它，所以第一级按记录直接加载、不带 gk3.s1why。
# 条目：场景给了第二级的选项时是测试条目 gk3-s1test.conf（排在最前，是默认项），否则是单一条目 gk3-android.conf。
# 每个场景都是：造测试盘 → QEMU（AAVMF + systemd-boot 257.13）→ 收串口 → 盘前后比对（只准多出 \EFI\gk3boot\log\boot-*.txt，
# misc 另由 check_misc.py 逐字节判）→ check_boot.py 判定。
#
# 观察模式（测试条目带 gk3.observe=1；第二级每次写 ESP 日志、不写 misc）：
#   real     boot_a = 真 gaokun3 boot.img（zboot 内核），实机 misc，gk3.slot=a：决策、读盘、SHA1、cmdline 与实机 /proc/cmdline
#            逐字节对拍（去掉新增的 androidboot.bootloader / gk3boot.*）；交接后它在 virt 上一行也不打（没有 PL011 驱动，
#            zboot stub 也不出声），只能从 QEMU -d int 看 CPU 进了内核虚拟地址，45 秒后停掉
#   linux-a  boot_a = Debian 通用内核 + 测试 initramfs + 带标记的 QEMU dtb，实机 misc（_a 已成功）→ /init 打出 cmdline、
#            dtb 标记、initrd 标记 → 关机：DTB 表、LoadFile2、LoadOptions 三条通路都通。acpi=off：固件自己也装 DTB 表，要被盖掉
#   linux-b  misc 改成 _b 15/6 未成功 → 决策选 _b、"会扣 tries 6→5" 但观察模式不写（盘比对：misc 逐字节未变）；
#            boot_b 的 cmdline 超过 511 字节（头 + extra_cmdline 拼接）且带一个旧的 androidboot.slot_suffix（要被替换）
#   force-a  同 linux-b 的 misc，选项加 gk3.slot=a → 决策照算照记，实际启动 _a（event=forced）
#   strictnx linux-a 换 AAVMF 的 strict-NX 固件（镜像保护最严的 edk2 配置）：缓冲区 LoadImage 的内核会不会被拒
#   espfull  linux-a + ESP 一个字节都不剩：建日志目录 VOLUME_FULL，记在屏幕上，照样交接（写日志失败不能挡启动）
#   badsha   boot_a 坏一个 kernel 字节（头里的 id 不变）→ SHA1(id) 不对 → fail-open：写日志、原因上屏幕、fail-open 菜单
#            （gk3.menupick=poweroff 当作选了关机）→ 由 gk3boot 关机；不写 OneShot、不复位，misc 逐字节不变
#   miscerr  QEMU blkdebug 让第二级读的 misc 前 64 KiB 里 LBA 154 读出 EIO（第一级只读 LBA 50–53 的记录，照常加载第二级）
#            → fail-open，同上
#
# 动作模式（不带 gk3.observe）：同一块盘、同一个变量库连开几次，每次都比对 misc 前后（check_misc.py）。分派开关缺省开
# （规格 8.1）：记录还没有迁移标记时第一次开机做 §4.10 的首跑迁移（BCB 为空也做），记录的 flags 多 bit0、留一份日志：
#   action-normal    实机 misc（_a 已成功）、记录里有旧 HAL 留下的停用字段 → 正常启动 _a；BCB / BCAB / VAB 逐字节不变，
#                    记录 streak=1、首跑迁移、停用字段清零、版本块只多 last_slot=a；第二次开机 ESP 零写入、屏幕上一行不打
#   action-tries     _b 15/3 未成功、"Android"从不标成功：第 1–3 次各扣 1（3→2→1→0，CRC 对），第 4 次落到 _a
#                    （event=fallback、记 GK3 事件、写一份日志），第 5 次仍在 _a 但不再重复记（没有新日志）；last_slot 随之 b→a
#   bcb-present      BCB = boot-recovery --wipe_data，gk3.dispatch=0 → 照常启动 _a、BCB 原样；第一次记 BCB_IGNORED 事件 + 日志，
#                    第二次不重复
#   vab-merging      VAB 合并中、active 槽 _b 不可启动 → 不回落到 _a（守卫）→ 执行端 why=merging，ESP 上没有 fastboot.img →
#                    fail-open（在按键菜单之前，gk3.menupick=poweroff 用在 fail-open 菜单上）→ gk3boot 关机；misc 一个字节不变
#   bcb-dispatch     gk3.dispatch=1 + 已迁移的 GK3 记录 + wipe BCB，ESP 上没有执行端 → 记日志、照常启动、BCB 原样（不消费）
#   migrate          gk3.dispatch=1、没有迁移标记、存量 wipe BCB → 首跑迁移：只清不执行、置标记（§4.10）
#   exec-missing     同 bcb-dispatch，BCB 换成 bootonce-bootloader
#   hint-last-slot   BCAB 的 CRC 坏了、记录的 last_slot = b → 按提示槽 _b 启动、不写 BCAB（规格 P11）
#
# boot_x 损坏（规格 8.7）：只对内容错误换槽，读取错误不写 BCAB；两槽都能启动（misc 变体 both-ok）：
#   boot-corrupt-switch  boot_a 的 SHA1(id) 不对 → BCAB 里 _a 标不可启动（15/0）、事件 boot_corrupt → 启动 _b（event=fallback）
#   boot-ioerr           blkdebug 让 boot_a 整份读出 EIO → 不标不可启动、不换槽 → fail-open；misc 逐字节不变
#   boot-corrupt-trial   试启动版本遇到 boot_a 内容损坏 → 不写 BCAB，标试启动失败（aux 7），预置 OneShot 后冷复位 →
#                        第一级加载当前版本 → 它标 _a 不可启动、启动 _b（同一次 QEMU 里两次开机）
#   boot-corrupt-trial-default  同上，但外层的默认项是 Windows（LoaderEntryDefault=auto-windows，ESP 上有假的 bootmgfw.efi），
#                        第一次开机经 HAL 关机钩子写的 OneShot 进来（OTA 装好后的重启）：试启动版本不预置 OneShot 的话，第二次开机进的是 Windows
#
# recovery放在boot里（BOARD_USES_RECOVERY_AS_BOOT）：boot_a的ramdisk多出first_stage_ramdisk/与system/bin/recovery：
#   rab-normal       动作模式、BCB空 → 正常启动，cmdline最后多一项androidboot.force_normal_boot=1；首跑迁移那一次留一份日志
#   rab-recovery     gk3.dispatch=1、已迁移记录、wipe BCB：#1–#3不加force_normal_boot启动boot_a（= recovery），BCB原样、
#                    不扣tries、不计boot_streak、分派计数1→3，交给recovery之前预置LoaderEntryOneShot = LoaderEntrySelected
#                    （规格P6）；#4同一份BCB第4次 → why=recovery_loop，ESP上没有执行端 →
#                    入口自己清BCB、记recovery_loop事件、计数清零，照常启动Android（带force_normal_boot）；
#                    #5再写同一份BCB ⇒ 从1数起，又交给recovery；#6冒充recovery做完清掉BCB → 正常启动
#
# S7c 执行端端到端（要 FBI_IMG / FBI_MODULES，见下面 need_exec；scripts/test-executor.sh 一键）：
#   exec-bootloader  BCB=bootonce-bootloader → 入口清 BCB、预置 OneShot、用 boot_a 的内核 + 版本目录里的 fastboot.img 起执行端 → /init 起 gadget
#                    （dummy_udc）+ 真 gk3-fastbootd（TCP）→ 宿主 fastboot getvar all、reboot bootloader（守护进程写 BCB、
#                    退出码 0）→ 冷重启又进执行端 → getvar all、reboot → Android
#   exec-wipe        BCB=--wipe_data（已迁移）→ 执行端免确认擦 userdata / metadata → 重启 → Android；userdata 头 4 KiB 全零
#   exec-bootloop    已确认的 _a 连续 5 次没开机完成 → 执行端 why=bootloop → fastboot reboot → Android（ok_streak 清零）
#   exec-tools       测试条目（gk3.action=fastboot gk3.dispatch=0，经 OneShot）→ 执行端（专用条目，不预置 OneShot）；分派关 ⇒
#                    reboot bootloader 原地重起（11）；之后 reboot → gk3-android.conf → 第一级 → 第二级 → Android
#   exec-other-systems  测试条目（gk3.action=menu，经 OneShot）→ 执行端挂上 efivarfs、主菜单列出 Other systems（外层有
#                    CONFIG_TIMEOUT_ONE_SHOT）→ 测试钩子按 up up ok 选它 → gk3-fastbootd --loader-menu 写
#                    LoaderConfigTimeoutOneShot=menu-force → 重启 → systemd-boot 停在菜单上、不倒计时（规格 8.11）
#
# 启动菜单（efi/boot/menu.c，规格 8.3–8.6；QEMU 里没有 PMIC 按不了键，用 gk3.menupick 当作选了某一项，它只用在本次运行
# 第一次要显示的菜单上）：
#   menu-poweroff    选关机 → 什么都不启动、QEMU 自己关掉
#   menu-other       选其他系统 → LoaderConfigTimeoutOneShot=menu-force → 冷复位 → systemd-boot 停在菜单上、不倒计时
#   menu-recovery    boot_a 是 recovery-as-boot 结构，选恢复模式 → 不加 force_normal_boot 启动 boot_a；misc 不变；
#                    交接之前 LoaderEntryOneShot = LoaderEntrySelected（gk3-s1test.conf，规格 P6）
#   menu-fastboot    版本目录里的 fastboot.img 换成测试 initramfs，选刷机模式 → 执行端（boot_a 的内核 + 它，执行端的 cmdline）；
#                    预置 OneShot 同上；misc 不变
#   menu-fastboot-bad 版本目录里的 fastboot.img 不是 gzip，选刷机模式 → 准备执行端失败 → fail-open（不改启动 Android）→
#                    串口敲"上、回车"选关机；misc 不变
#   menu-fox         EFI/gk3recovery/ramdisk.img 在，选第三方 Recovery → boot_a 的内核 + 这一份 initrd；misc 不变；预置 OneShot
#   menu-fox-absent  没有 ramdisk.img，选第三方 Recovery → 不可用，按"启动 Android"处理
#   failopen-menu    两个 boot_x 都损坏（内容错误）、没有执行端 → fail-open 菜单（menupick=poweroff）→ 关机，不复位、
#                    不写 OneShot、misc 不变
#   failopen-trial   试启动版本遇到 VAB 合并中、_b 不可启动且没有执行端 → fail-open，记录标试启动失败（aux 4）；
#                    menupick=android → 预置 OneShot（规格 P6）→ 冷复位 → 第一级加载当前版本（它同样 fail-open 时停下）
#   failopen-keys    fail-open 菜单画出来（不给 menupick），串口敲"上、回车"选关机 → 由 gk3boot 关机；菜单画出之后的日志
#                    只进 ESP 日志，不经 ConOut 叠在菜单上（屏幕上 menu: items 之后没有 menu.c 的行）
#   failopen-handoff BCB=bootonce-bootloader → 预置 OneShot（规格 P6）→ 交给执行端失败（boot_x 的内核以 MZ 开头但不是 PE，
#                    LoadImage 报 UNSUPPORTED）→ fail-open → 串口按键选关机 → 关机之前撤销这次预置的 OneShot：
#                    关机之后 LoaderEntryOneShot 不在，下一次开机外层照常启动默认项
#   failopen-idle    （不在缺省列表）fail-open 不给 menupick → 300 秒没有输入 → 由 gk3boot 关机；菜单之后的日志同上
#
# 两级加载（第一级 efi/stage1/stage1.c；fixture.py mkdisk --layout s1|legacy）。第二级用本次构建的 gk3boot.efi（real）或假第二级
# qemu/fake-s2.c（print / return / reset：先在串口上打出自己所在的目录与收到的 LoadOptions）。用真第二级的场景大多让它跑观察模式
# （测试条目带 gk3.observe=1）：它不写 misc，misc 的变化就只来自第一级，而它的 ESP 日志里有第一级交来的 load_options，cmdline 里
# 有 androidboot.gk3boot.s1 / dir / trial / s1why（check_boot.py 从期望的 load_options 推出）。版本目录名与本次构建的版本串不同时，
# 第二级记一条 note（规格 5.5 的 gk3.ver），观察模式的日志里照样有，不算错误。
#   s1-cur              记录有当前版本 → 加载它（指针文件指着别的版本也不用）→ 动作模式启动 Android；版本块不变
#   s1-options          测试条目带 gk3.slot=b 与伪造的 gk3.trial=1 → 原样转交 gk3.slot=b，伪造的键被去掉
#   s1-trial-ok         登记文件 → 采纳、left 3→2、记录写回 → 试启动版本（gk3.trial=1）；观察模式不写 OneShot
#   s1-trial-action     同上但是动作模式：试启动版本选项解析完就预置 LoaderEntryOneShot = LoaderEntrySelected，只写一次
#                       （规格 9.2：试启动版本自己卡死、复位或 Android 中途崩溃都回到这里；开机完成时由 HAL 删除）
#   s1-trial-repeat     同一 id 已采纳 → 不重新采纳，只扣次数 2→1
#   s1-trial-same       登记版本 = 当前版本 → 只记 id、不试启动
#   s1-trial-return     试启动版本立即返回 → 同一次开机标失败（事件 15 aux 3）、改加载当前版本（gk3.s1why=trial_returned）
#   s1-trial-reset      试启动版本立即冷复位 → 3 次后（left 用完，事件 15 aux 1）改用当前版本；第 5、6 次仍是当前版本，
#                       记录里的失败版本不变
#   s1-trial-missing    登记的版本目录不存在 → 立即标失败（事件 15 aux 5）
#   s1-trial-nowrite    记录所在扇区写不进去（blkdebug）→ 这次不试启动；没有当前版本、没有指针 → 目录扫描跳过试启动版本
#   s1-nowrite-failed   记录里 0.4.1 试启动已失败（它立即冷复位）、没有当前版本与指针，新登记 0.4.2，记录写不进去 → 不试 0.4.2；
#                       扫描按读到的记录跳过失败的 0.4.1、按"没被采纳"跳过 0.4.2 → 加载 0.3.9
#   s1-failed-adopt     s1-nowrite-failed 的对照（记录写得进去）：采纳 0.4.2、覆盖失败的 0.4.1 → 试启动 0.4.2
#   s1-norecord-pointer 记录全零 → 按指针文件加载（gk3.s1why=no_cur,pointer），不扫描；动作模式的第二级在记录里记事件 16
#   s1-norecord-scan    记录全零、没有指针 → 目录扫描按版本降序（0.10.0 > 0.9.0）
#   s1-record-newer     记录的版本号是 2（以后的格式）+ 登记文件 → 不重建、不写，按指针文件加载；misc 逐字节不变
#   s1-none             没有任何版本目录 → LoaderConfigTimeoutOneShot=menu-force → 冷复位 → systemd-boot 停在菜单上
# legacy-*（0.3.0 布局，第二级是 v0.3.0 发布版：GK3_LEGACY_EFI 或 build/cache/legacy/）：
#   legacy-migrate          旧入口条目（含计数用完的 b+0-3）照 postinstall 迁移后 → 改写的旧条目 → 第一级 → 新第二级试启动
#   legacy-trial-reset      同上，新第二级换成立即冷复位的假第二级：第 1–3 次加载它，第 4–6 次按指针文件（迁移时写的
#                           0.3.0）加载真实的 0.3.0（它的日志是 mode: action dispatch=on，来自保留的 options）；失败的版本
#                           一直留在记录里；第 4 次之后删掉登记文件（冒充新 HAL 的收尾）
#   legacy-trial-reset-scan 同上但没有指针文件：第 4–6 次目录扫描跳过失败的版本、加载 0.3.0
# visor-*（给了 VISOR_EFI 才跑）：外层换成 Visor（fixture.py mkdisk --visor，boot.conf 按规格 3.1），第一级、第二级照旧。
# Visor 的图形菜单不往串口打字，菜单出没出来看它写在 ESP 上的 \EFI\visor\boot.log（qemu/check_visor.py）：
#   visor-boot        boot.conf (b)（只有 Android，autoboot=1）→ gk3-android → 第一级 → 第二级 → Android，不出菜单；
#                     #2 版本目录里换成打印 LoaderEntrySelected 的假程序：Visor 给的条目 ID 是 gk3-android
#   visor-oneshot     boot.conf (a)（有 Windows，autoboot=0）、默认项设成 Windows，HAL 关机钩子写了 OneShot=gk3-android → 不出菜单
#                     启动 Android；试启动版本遇到 boot_a 内容损坏 → 预置 OneShot、复位 → 仍不出菜单启动 gk3-android →
#                     当前版本标 _a 不可启动、启动 _b；Windows 一次也没启动
#   visor-menu-force  boot.conf (a)，没有任何版本目录 → 第一级写 LoaderConfigTimeoutOneShot=menu-force → 复位 →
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
    SCEN=(linux-a linux-b force-a strictnx espfull badsha miscerr
          action-normal action-tries bcb-present vab-merging bcb-dispatch migrate exec-missing hint-last-slot
          boot-corrupt-switch boot-ioerr boot-corrupt-trial boot-corrupt-trial-default
          rab-normal rab-recovery
          menu-poweroff menu-other menu-recovery menu-fastboot menu-fastboot-bad menu-fox menu-fox-absent failopen-menu failopen-trial
          failopen-keys failopen-handoff
          s1-cur s1-options s1-trial-ok s1-trial-action s1-trial-repeat s1-trial-same s1-trial-return s1-trial-reset
          s1-trial-missing s1-trial-nowrite s1-nowrite-failed s1-failed-adopt s1-norecord-pointer s1-norecord-scan
          s1-record-newer s1-none
          legacy-migrate legacy-trial-reset legacy-trial-reset-scan)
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
IMARK_EXE=gk3-initrd-exe-$RUN     # 冒充执行端（版本目录里的 fastboot.img）的 initramfs，menu-fastboot 用
$FX initramfs --init "$P/init" --marker "$IMARK_EXE" --out "$P/initramfs-exe.cpio.gz" || exit 1
python3 qemu/qemu_run.py --dumpdtb "$P/virt.dtb" --machine-opts acpi=off || exit 1
for s in a b; do
    $FX fdt-mark "$P/virt.dtb" "$P/dtb-$s.dtb" gk3,fixture-marker "gk3boot-dtb-$s-$RUN" || exit 1
done
# boot_a：普通长度；boot_b：> 511 字节（切进 extra_cmdline）+ 一个旧的 slot_suffix（gk3_cmdline_android 要换掉它）
CL_A="console=ttyAMA0 panic=-1 androidboot.hardware=gaokun3 gk3fixture=linux-a"
PAD=$(printf 'x%.0s' $(seq 1 560))
CL_B="console=ttyAMA0 panic=-1 androidboot.hardware=gaokun3 androidboot.slot_suffix=_z gk3pad=$PAD gk3fixture=linux-b"
$FX mkbootimg --kernel "$C/vmlinuz" --ramdisk "$P/initramfs.cpio.gz" --dtb "$P/dtb-a.dtb" --cmdline "$CL_A" \
    --name linux-a --out "$P/linux-a.img" || exit 1
$FX mkbootimg --kernel "$C/vmlinuz" --ramdisk "$P/initramfs.cpio.gz" --dtb "$P/dtb-b.dtb" --cmdline "$CL_B" \
    --name linux-b --out "$P/linux-b.img" || exit 1
# boot_a的recovery-as-boot版：base cmdline里故意带一个force_normal_boot（gk3_cmdline_android总是去掉它，要时再加）
$FX mkbootimg --kernel "$C/vmlinuz" --ramdisk "$P/initramfs-rab.cpio.gz" --dtb "$P/dtb-a.dtb" \
    --cmdline "$CL_A androidboot.force_normal_boot=1" --name linux-a-rab --out "$P/linux-a-rab.img" || exit 1
for v in b-active b-try3 bcb-wipe bcb-wipe-migrated merging bcb-bootloader-migrated bootloop bcab-bad both-ok; do
    $FX misc --variant $v --out "$P/misc-$v.bin" || exit 1
done

if [ -n "${FBI_IMG:-}" ] && [ -s "${FBI_IMG:-}" ] && [ -s "${FBI_MODULES:-/nonexistent}/order" ]; then
    $FX exec-initrd --img "$FBI_IMG" --modules "$FBI_MODULES" --out "$P/exec.initrd" || exit 1
    # exec-other-systems：主菜单第 0 项起，up 绕到最后一项 Power off，再 up 是 Other systems，ok 选它
    $FX exec-initrd --img "$FBI_IMG" --modules "$FBI_MODULES" --out "$P/exec-keys.initrd" --keys "up up ok" || exit 1
fi
# legacy-*：v0.3.0 发布版的 gk3boot.efi（版本与 sha256 同 qemu/fetch-legacy-efi.sh）
LEGACY=build/cache/legacy/gk3boot.efi
LEGACY_SHA=279b2a5484c89b2b12e9bba2686bf72b2bb37530cf6e66e01c9da41a65791341
if [ -n "${GK3_LEGACY_EFI:-}" ]; then
    mkdir -p "$(dirname "$LEGACY")" && cp "$GK3_LEGACY_EFI" "$LEGACY"
fi
if [ -s "$LEGACY" ] && [ "$(sha256sum "$LEGACY" | cut -d' ' -f1)" = "$LEGACY_SHA" ]; then
    echo "  旧版第二级：gk3boot 0.3.0 sha256=${LEGACY_SHA:0:16}…"
else
    echo "  旧版第二级：没有（legacy-* 场景会失败；宿主上跑 qemu/fetch-legacy-efi.sh，或给 GK3_LEGACY_EFI）"
fi
if [ -n "${VISOR_EFI:-}" ] && [ -s "${VISOR_EFI:-}" ]; then
    echo "  外层 Visor：$(LC_ALL=C grep -aoE '[0-9]+\.[0-9]+\.[0-9]+-[0-9A-Za-z.+-]+' "$VISOR_EFI" | head -1) sha256=$(sha256sum "$VISOR_EFI" | cut -c1-16)…"
else
    echo "  外层 Visor：没有（visor-* 场景不跑；给 VISOR_EFI）"
fi

# ---------------------------------------------------------------- 一次运行
# 本次构建的第二级所在的版本目录（与它编进去的版本串相同，第二级不另记 note）
V=$BOOT_VERSION
mget() { python3 -c 'import json,sys;print(json.load(open(sys.argv[1])).get(sys.argv[2]) or "")' "$1/manifest.json" "$2"; }
# s1opts 外层选项 版本目录 0|1 [s1why]：第一级交给第二级的 LoadOptions（gk3_s1_loadopts 的写法，这里独立拼一遍）
s1opts() {
    printf '%s%sgk3.s1=%s gk3.s1abi=1 gk3.ver=%s gk3.trial=%s%s' "$1" "${1:+ }" "$BOOT_VERSION" "$2" "$3" "${4:+ gk3.s1why=$4}"
}

# run_one 名字 目录 [qemu_run 额外参数...] -- [check_boot 参数...]：观察模式的一次启动（第二级每次写 ESP 日志，misc 不变）
run_one() {
    local name=$1 d=$2 rc=0
    shift 2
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
        --manifest "$d/manifest.json" --version "$BOOT_VERSION" --load-options "$(s1opts "$(mget "$d" gk3boot_options)" "$V" 0)" \
        "${c[@]}" || rc=1
    vis "$d" LoaderEntryOneShot "(absent)" || rc=1
    return $rc
}

# 动作模式的一次启动：act_run 场景 目录 序号 [OneShot]。用全局数组 Q（qemu_run 额外参数）、C（check_boot 参数）、
# M（check_misc 参数）。盘和变量库接着上一次用（这才是"每次开机"）。OneShot：跑完之后 LoaderEntryOneShot 的期望值，
# 缺省不存在（交给 recovery / 执行端 / 第三方 Recovery 时第二级把它写成 LoaderEntrySelected，规格 P6）。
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
        --load-options "$(s1opts "$(mget "$d" gk3boot_options)" "$V" 0)" "${C[@]}" || rc=1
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

# s1fresh 目录 第二级选项 [mkdisk 参数…]：s1 布局的测试盘，版本目录 $V 里是本次构建的第二级，current = $V，
# GK3 记录的 cur_ver = $V（记录无效时 misc-set 先建一份空记录：没有迁移标记）。选项为空时不写测试条目（gk3-android.conf）。
s1fresh() {
    local d=$1 o=$2
    shift 2
    local so=()
    [ -n "$o" ] && so=(--s1-options "$o")
    fresh "$d" --layout s1 --s2-dir "$V=real" --current "$V" "${so[@]}" "$@" && \
        $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur "$V" >/dev/null
}

# ---------------------------------------------------------------- S7c：执行端端到端（exec-*）
# 要 FBI_IMG（build/fastboot/fastboot.img，带真 gk3-fastbootd）与 FBI_MODULES（与测试内核同版本的模块，
# initramfs/test/run-tests.sh --prep 取的 build/cache-fbi/modules）；测试内核也必须是 build/cache-fbi/vmlinuz
# （scripts/test-boot.sh 在两样都在时自动这么配）。ESP 上的 fastboot.img = 原样 + 测试 overlay（模块、test-hook）。
FBPORT=15554
need_exec() {
    [ -n "${FBI_IMG:-}" ] && [ -s "$FBI_IMG" ] && [ -n "${FBI_MODULES:-}" ] && [ -s "$FBI_MODULES/order" ] && [ -s "$P/exec.initrd" ] \
        || { echo "✗ 缺 FBI_IMG / FBI_MODULES（用 scripts/test-executor.sh 跑，或先 build-fastboot-img.sh + run-tests.sh --prep）"; return 1; }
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

# ---------------------------------------------------------------- 两级加载（s1-*、legacy-*）
S1OBS="gk3.observe=1"
LEGACY_OPTS="gk3.observe=0 gk3.hint=a gk3.dispatch=1"
# 串口里假第二级的那一行：fake_line 模式 版本目录 LoadOptions
fake_line() { printf 'GK3-FAKE-S2 %s dir="\\EFI\\gk3boot\\%s\\" load_options="%s"' "$1" "$2" "$3"; }
legacy_ok() {
    [ -s "$LEGACY" ] && [ "$(sha256sum "$LEGACY" | cut -d' ' -f1)" = "$LEGACY_SHA" ] && return 0
    echo "✗ 没有 v0.3.0 发布版的 gk3boot.efi（$LEGACY，sha256 $LEGACY_SHA）"
    return 1
}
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
# 观察模式的真第二级经第一级启动 Android：s1_obs 场景 目录 序号 版本目录 trial(0|1) [s1why] [boot_x 槽]
s1_obs() {
    local name=$1 d=$2 k=$3 ver=$4 tr=$5 why=${6:-} slot=${7:-a}
    s1_boot "$name" "$d" "$k" --version "$BOOT_VERSION" --kind linux --mode observe \
        --bootimg "$P/linux-$slot.img" --slot "$slot" --event "$([ "$slot" = a ] && echo none || echo forced)" \
        --load-options "$(s1opts "$(mget "$d" gk3boot_options)" "$ver" "$tr" "$why")" \
        --dt-marker "gk3boot-dtb-$slot-$RUN" --initrd-marker "$IMARK"
}
no_fake() { t "串口：没有假第二级起来" sh -c "! grep -q 'GK3-FAKE-S2' '$1'"; }

# boot-corrupt-trial、boot-corrupt-trial-default、visor-oneshot 共用（同一次 QEMU 的两次开机，s1_run 之后）：试启动版本 0.4.1
# 遇到 boot_a 内容损坏 → 不写 BCAB、标试启动失败（aux 7），预置 OneShot = LoaderEntrySelected 后冷复位 → 第一级加载当前版本 →
# 它标 _a 不可启动、启动 _b。ct_check 场景 目录 外层给的条目 ID
ct_check() {
    local s=$1 d=$2 id=$3 r=0
    t "两次开机、各留一份日志" test "$(wc -l < "$d/newlogs-1.txt")" = 2 || r=1
    $FX esp-get "$d/disk.img" "$d/manifest.json" "$(sort -V "$d/newlogs-1.txt" | head -1)" "$d/log-1a.txt" || r=1
    t "第 1 次（试启动版本 0.4.1）：boot_a 内容错误 → 不写 BCAB、标试启动失败、冷复位" sh -c "
        grep -q '^load_options: \".*gk3.ver=0.4.1 gk3.trial=1\"\$' '$d/log-1a.txt' &&
        grep -q '^note: boot_a content error (boot_a: SHA1(id) MISMATCH: .*) seen by the trial version 0.4.1: BCAB NOT written; marking the trial failed (aux 7) and restarting' '$d/log-1a.txt' &&
        grep -q '^gk3boot.result=trial-failed ' '$d/log-1a.txt' && ! grep -q '^misc: wrote' '$d/log-1a.txt'" || r=1
    t "  一开始就预置 LoaderEntryOneShot = LoaderEntrySelected = $id（试启动，规格 9.2）；复位之前值还在，不再写（规格 8.7、P6）" \
        python3 - "$d/log-1a.txt" "$id" <<'EOF'
import sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
e = L.index("oneshot: LoaderEntryOneShot=%s (LoaderEntrySelected) written before the rest of this boot (trial version) "
            "(read back OK)" % sys.argv[2])
a = next(i for i, x in enumerate(L) if x.startswith("note: boot_a content error ") and "seen by the trial version" in x)
b = L.index("oneshot: LoaderEntryOneShot=%s (LoaderEntrySelected) already written in this run, not written again before "
            "the restart" % sys.argv[2])
c = next(i for i, x in enumerate(L) if x.startswith("gk3boot.result=trial-failed "))
assert e < a < b < c, (e, a, b, c)
assert sum(x.startswith("oneshot: ") for x in L) == 2, "only the two oneshot lines"
EOF
    [ $? = 0 ] || r=1
    s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --streak 1 \
        --load-options "$(s1opts "" "$V" 0)" --bootimg "$P/linux-b.img" --slot b --event fallback \
        --log-has '^note: boot_a content error .*: _a marked unbootable, event boot_corrupt \(aux 2\); selected again: boot slot=_b ' \
        --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK" || r=1
    # 事件：s2_trial_failed（_a，aux 7）、boot_corrupt（_a，aux 2）、首跑迁移、回落（_b）
    python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcab "a=15/0 b=14/1/ok" \
        --rec-streak 1 --rec-flags 0x3 --rec-events 4 --rec-event fallback:b:0 --rec-has-event s2_trial_failed:a:7 \
        --rec-has-event boot_corrupt:a:2 --s2 state=failed --s2 trial=0.4.1 --s2 left=0 --s2 cur="$V" \
        --s2 last=2 || r=1
    # 第二次开机外层读到 OneShot 就删；当前版本正常启动 Android，不预置
    vis "$d" LoaderEntryOneShot "(absent)" || r=1
    return $r
}

# fail-open 菜单画出之后（评审 B1）：屏幕（串口）上 "menu: items" 那一行之后不再有 menu.c 的行，ESP 日志里照样有。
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
# vfresh 目录 a|b [mkdisk 参数…]：同 s1fresh（版本目录 $V 是本次构建的第二级，current 与记录的 cur_ver 都是 $V），
# 外层换成 Visor，boot.conf 取规格 3.1 的 (a) 或 (b)；gk3-android.conf 不带 options（要带用 --android-options）
vfresh() {
    local d=$1 c=$2
    shift 2
    fresh "$d" --layout s1 --visor "$VISOR_EFI" --visor-conf "$c" --s2-dir "$V=real" --current "$V" "$@" && \
        $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur "$V" >/dev/null
}
# Visor 写在 ESP 上的日志（保留最近 3 次开机）→ 目录/visor-<序号>.log
vlog() { $FX esp-get "$1/disk.img" "$1/manifest.json" EFI/visor/boot.log "$1/visor-$2.log"; }

OBS="gk3.observe=1"
for s in "${SCEN[@]}"; do
    d=$O/$s
    case $s in
    real)
        say "real：真 gaokun3 boot.img（$(basename "${BOOTIMG:-?}")）→ 决策 / SHA1 / cmdline 与实机对拍 → 交给 zboot stub"
        s1fresh "$d" "$OBS gk3.slot=a" --bootimg "$BOOTIMG" && \
        run_one real "$d" --stop-on "handoff: StartImage" --stop-delay 45 --trace-int "$d/int.log" -- \
            --kind real --bootimg "$BOOTIMG" --slot a --event forced \
            --decision "boot slot=_a active=_a fallback=0" --proc-vector "$PROC_VEC" --int-log "$d/int.log" ;;
    linux-a)
        say "linux-a：通用 arm64 内核经 H2 起到 initramfs（DTB 表 / LoadFile2 / LoadOptions）"
        s1fresh "$d" "$OBS" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && \
        run_one linux-a "$d" --machine-opts acpi=off -- \
            --kind linux --bootimg "$P/linux-a.img" --slot a --event none \
            --decision "boot slot=_a active=_a fallback=0" \
            --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" ;;
    linux-b)
        say "linux-b：misc 选 _b（会扣 tries，但观察模式不写）+ 长 cmdline + 旧 slot_suffix"
        s1fresh "$d" "$OBS" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" && \
        run_one linux-b "$d" --machine-opts acpi=off -- \
            --kind linux --bootimg "$P/linux-b.img" --slot b --event none \
            --decision "boot slot=_b active=_b fallback=0" --would-write "_b tries 6 -> 5" \
            --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK" ;;
    force-a)
        say "force-a：同 linux-b 的 misc，gk3.slot=a 强制 _a"
        s1fresh "$d" "$OBS gk3.slot=a" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" && \
        run_one force-a "$d" --machine-opts acpi=off -- \
            --kind linux --bootimg "$P/linux-a.img" --slot a --event forced \
            --decision "boot slot=_b active=_b fallback=0" --would-write "_b tries 6 -> 5" \
            --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" ;;
    strictnx)
        say "strictnx：linux-a 换 AAVMF strict-NX 固件"
        s1fresh "$d" "$OBS" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && \
        run_one strictnx "$d" --machine-opts acpi=off --code "$CODE_NX" -- \
            --kind linux --bootimg "$P/linux-a.img" --slot a --event none \
            --decision "boot slot=_a active=_a fallback=0" \
            --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" ;;
    espfull)
        say "espfull：ESP 写满 —— 日志写不进去，照样启动"
        s1fresh "$d" "$OBS" --variant espfull --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && \
        run_one espfull "$d" --machine-opts acpi=off -- \
            --kind linux --espfull --bootimg "$P/linux-a.img" --slot a --event none \
            --decision "boot slot=_a active=_a fallback=0" \
            --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" ;;
    badsha)
        say "badsha：boot_a 的 SHA1(id) 对不上 → fail-open 菜单（menupick=poweroff）→ 由 gk3boot 关机（不写 OneShot、不复位）"
        s1fresh "$d" "$OBS gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --corrupt-a && \
        run_one badsha "$d" -- --kind failopen --stage boot --decision "boot slot=_a active=_a fallback=0" \
            --log-has '^!! FAIL-OPEN at boot: boot_a: SHA1\(id\) MISMATCH' ;;
    miscerr)
        say "miscerr：第二级读 misc 时 EIO（QEMU blkdebug）→ fail-open，同上"
        s1fresh "$d" "$OBS gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && {
            # misc 在 LBA 34–2047；第二级读前 64 KiB（LBA 34–161），第一级只读 misc+8 KiB 的记录（LBA 50–53）。
            # 注入点选 LBA 154：避开 GPT（0–33）与记录、也避开 PartitionDxe 在 misc 这个子分区上探 MBR / GPT /
            # El Torito / UDF 时读的几处（≤ LBA 106）
            printf '[inject-error]\nevent = "read_aio"\nerrno = "5"\nsector = "154"\n' > "$d/blkdebug.cfg"
            run_one miscerr "$d" --blkdebug "$d/blkdebug.cfg" -- --kind failopen --stage misc; } ;;
    action-normal)
        say "action-normal：动作模式；_a 已成功 → 正常启动；首跑迁移、停用字段清零、last_slot=a；第二次 ESP 零写入"
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --retired-bytes >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 1
               --log-has '^dispatch: action=migrate why=none count=0$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event migrated:-:1 --rec-retired-zero
               --s2 cur="$V" --s2 state=none --s2 last=1)
            act_run "$s" "$d" 1 || r=1
            # Android 开机完成（HAL 清 boot_streak）之后再开一次：已迁移，正常路径 ESP 零写入、屏幕上一行不打
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 >/dev/null || r=1
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 1
               --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-retired-zero --s2-unchanged)
            act_run "$s" "$d" 2 || r=1
            [ $r = 0 ]; } ;;
    action-tries)
        say "action-tries：_b 15/3 未成功，Android 从不标成功 → 扣 3 次、第 4 次回落 _a、第 5 次不重复记"
        s1fresh "$d" "gk3.observe=0" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-try3.bin" && {
            r=0
            Q=(--machine-opts acpi=off)
            for k in 1 2 3; do
                C=(--kind linux --bootimg "$P/linux-b.img" --slot b --event none --streak $k
                   --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK")
                # 第 1 次：首跑迁移（留一份日志）；之后正常路径不写 ESP
                if [ $k = 1 ]; then
                    C+=(--log-has '^dispatch: action=migrate '
                        --log-has '^oneshot: LoaderEntryOneShot=gk3-s1test\.conf \(LoaderEntrySelected\) written before the rest of this boot \(the slot is still being verified\) \(read back OK\)$')
                else C+=(--no-log); fi
                M=(--bcab "a=14/1/ok b=15/$((3 - k))" --rec-streak $k --rec-flags 1 --rec-events 1 --s2 last=2)
                # 扣了 tries（_b 还在验证）：写完 BCAB 就预置 OneShot = LoaderEntrySelected（规格 9.2），中途崩溃
                # 或重启都回到这里；下一次开机 systemd-boot 读到就删
                act_run "$s" "$d" $k gk3-s1test.conf || r=1
            done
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
               --log-has '^note: bcb: kind=wipe command="boot-recovery" present; dispatch is off \(E-K7\): NOT consumed, NOT cleared, booting Android'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 0 --rec-events 1 --rec-event bcb_ignored:-:3 --rec-bcb-seen)
            act_run "$s" "$d" 1 || r=1
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 2
               --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 2 --rec-flags 0 --rec-events 1 --rec-event bcb_ignored:-:3 --rec-bcb-seen)
            act_run "$s" "$d" 2 || r=1
            [ $r = 0 ]; } ;;
    vab-merging)
        say "vab-merging：VAB 合并中、_b 不可启动 → 守卫：不回落 _a → 执行端 why=merging 不可用 → fail-open（menupick=poweroff）→ 关机"
        s1fresh "$d" "gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-merging.bin" && {
            Q=()
            C=(--kind failopen --stage decision --decision "merging slot=_b active=_b fallback=0"
               --log-has '^vab: valid merge_status=3 source=_a$'
               --log-has 'merging: the executor \(why=merging\) is unavailable: .*fastboot\.img: not on the ESP')
            M=(--unchanged)
            act_run "$s" "$d" 1; } ;;
    bcb-dispatch)
        say "bcb-dispatch：gk3.dispatch=1 + 已迁移记录 + wipe，但 ESP 上没有执行端 → 记日志、照常启动、BCB 原样（不消费）"
        s1fresh "$d" "gk3.dispatch=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-bcb-wipe-migrated.bin" && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 1
               --log-has '^mode: action dispatch=on '
               --log-has '^dispatch: action=executor why=wipe count=1$'
               --log-has '^note: executor \(why=wipe\) unavailable: .*fastboot\.img: not on the ESP .* -- booting Android instead \(BCB left as is\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            # 分派计数也不记（用进来之前那份记录）；"看到但没消费"的那份 BCB 照分派关时的规矩记一次 bcb_ignored
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event bcb_ignored:-:3 --rec-bcb-seen --rec-dispatch 0:0
               --s2 last=1)
            act_run "$s" "$d" 1; } ;;
    exec-bootloader)
        say "exec-bootloader（S7c 端到端）：BCB=bootonce-bootloader → gk3boot 清 BCB、经 H2 引导同一个 boot_a 的内核 + fastboot.img"
        say "  → /init 起 gadget（dummy_udc）+ 真 gk3-fastbootd（TCP）→ 宿主 fastboot getvar all / reboot bootloader → 再进一次 → reboot → Android"
        need_exec && s1fresh "$d" "gk3.dispatch=1 gk3.fbtcp=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-bcb-bootloader-migrated.bin" --fastboot-img "$P/exec.initrd" && {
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
            t "  两次进之前都预置 LoaderEntryOneShot = LoaderEntrySelected（规格 P6）" \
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
            t "#2 fastboot reboot → Android（fake init 跑起来，cmdline 带 androidboot.gk3boot.mode=action 与 s1 / dir）" sh -c "
                grep -q 'GK3-INIT hello from the fixture initramfs' '$d/serial.txt' &&
                grep -q 'androidboot.slot_suffix=_a' '$d/serial.txt' && grep -q 'androidboot.gk3boot.mode=action' '$d/serial.txt' &&
                grep -q 'androidboot.gk3boot.s1=$BOOT_VERSION androidboot.gk3boot.dir=$V ' '$d/serial.txt'" || r=1
            t "QEMU 跑完（Android 关机）而不是超时" grep -q '^# qemu exit=0' "$d/serial.log" || r=1
            echo "misc（开机前 → 全部跑完）："
            python3 qemu/check_misc.py "$d/misc-before.bin" "$d/misc-after.bin" --bcb-cleared --rec-streak 1 \
                --rec-ok-streak 1 --rec-flags 1 --rec-events 0 --rec-dispatch 0:0 --s2 last=1 || r=1
            [ $r = 0 ]; } ;;
    exec-wipe)
        say "exec-wipe（S7c 端到端）：BCB=boot-recovery --wipe_data（已迁移）→ 执行端免确认擦 userdata / metadata → 回 Android"
        need_exec && s1fresh "$d" "gk3.dispatch=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-bcb-wipe-migrated.bin" --fastboot-img "$P/exec.initrd" && {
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
        say "exec-bootloop（S7c 端到端）：已确认的 _a 连续 5 次没开机完成 → 执行端菜单 why=bootloop → fastboot reboot → Android"
        need_exec && s1fresh "$d" "gk3.dispatch=1 gk3.fbtcp=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-bootloop.bin" --fastboot-img "$P/exec.initrd" && {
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
        say "exec-tools（S7c 端到端）：测试条目（gk3.action=fastboot gk3.dispatch=0，经 OneShot）→ 执行端 → reboot → gk3-android.conf"
        need_exec && s1fresh "$d" "gk3.action=fastboot gk3.dispatch=0 gk3.fbtcp=1" --s1-oneshot \
            --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --fastboot-img "$P/exec.initrd" && {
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
                grep -q 'androidboot.gk3boot.s1=$BOOT_VERSION androidboot.gk3boot.dir=$V ' '$d/serial.txt' &&
                ! grep -q 'GK3-FAKE-ANDROID booted' '$d/serial.txt'" || r=1
            echo "misc（开机前 → 全部跑完）："
            # 执行端那次不计 boot_streak；回 Android 那次（gk3-android.conf，分派缺省开）做首跑迁移
            python3 qemu/check_misc.py "$d/misc-before.bin" "$d/misc-after.bin" --rec-streak 1 --rec-flags 1 \
                --rec-events 1 --rec-event migrated:-:1 --s2 last=1 || r=1
            [ $r = 0 ]; } ;;
    exec-other-systems)
        say "exec-other-systems（规格 8.11）：执行端主菜单 Other systems → LoaderConfigTimeoutOneShot=menu-force → 重启 → systemd-boot 停在菜单上"
        need_exec && s1fresh "$d" "gk3.action=menu gk3.dispatch=0" --s1-oneshot \
            --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --fastboot-img "$P/exec-keys.initrd" && {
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
            # 执行端只读了 misc：BCB、BCAB、GK3 记录都不动（gk3.action 的那一次也不计 boot_streak）
            python3 qemu/check_misc.py "$d/misc-before.bin" "$d/misc-after.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    exec-missing)
        say "exec-missing（S7c）：BCB=bootonce-bootloader（已迁移）但 ESP 上没有 fastboot.img → 照常启动 Android，BCB 不消费"
        s1fresh "$d" "gk3.dispatch=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-bcb-bootloader-migrated.bin" && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --streak 1
               --log-has '^note: executor \(why=bootloader\) unavailable: .*not on the ESP .* -- booting Android instead \(BCB left as is\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event bcb_ignored:-:1 --rec-bcb-seen --rec-dispatch 0:0
               --s2 last=1)
            act_run "$s" "$d" 1; } ;;
    hint-last-slot)
        say "hint-last-slot：BCAB 的 CRC 坏了、记录的 last_slot = b → 按提示槽 _b 启动、不写 BCAB（规格 P11）"
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-bcab-bad.bin" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-last b >/dev/null && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-b.img" --slot b --event bcab_invalid --streak 1
               --decision "bcab_invalid slot=_b active=_b fallback=0"
               --log-has '^hint: _b \(last_slot\)$'
               --log-has '^note: bcab invalid \(.*\): booting hint _b without writing misc'
               --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event migrated:-:1 --s2 last=2 --s2 cur="$V")
            act_run "$s" "$d" 1; } ;;
    boot-corrupt-switch)
        say "boot-corrupt-switch：boot_a 内容损坏（SHA1(id)）→ _a 标不可启动、事件 boot_corrupt → 启动 _b"
        s1fresh "$d" "" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-both-ok.bin" --corrupt-a && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-b.img" --slot b --event fallback --streak 1
               --decision "boot slot=_a active=_a fallback=0"
               --log-has '^note: boot_a content error \(boot_a: SHA1\(id\) MISMATCH: .*\): _a marked unbootable, event boot_corrupt \(aux 2\); selected again: boot slot=_b active=_a fallback=1 '
               --log-has '^misc: wrote \+0x800: _a marked unbootable \(read back OK, crc OK; '
               --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK")
            # 事件：boot_corrupt（_a，aux 2 = SHA-1）、首跑迁移、回落（_b，aux = active _a）
            M=(--bcab "a=15/0 b=14/1/ok" --rec-streak 1 --rec-flags 0x3 --rec-events 3 --rec-event fallback:b:0
               --rec-has-event boot_corrupt:a:2 --s2 last=2)
            act_run "$s" "$d" 1; } ;;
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
    boot-corrupt-trial|boot-corrupt-trial-default)
        say "$s：试启动版本 0.4.1 遇到 boot_a 内容损坏 → 不写 BCAB、标试启动失败（aux 7）、预置 OneShot、复位 →"
        say "  第一级加载当前版本 → 它标 _a 不可启动、启动 _b"
        win=()
        [ "$s" = boot-corrupt-trial-default ] && win=(--windows) && \
            say "  外层的默认项是 Windows（LoaderEntryDefault=auto-windows），第一次开机经 HAL 关机钩子写的 OneShot 进来"
        s1fresh "$d" "" "${win[@]}" --s2-dir 0.4.1=real --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-both-ok.bin" --corrupt-a && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-trial 0.4.1 --s2-state pending --s2-left 3 --s2-slot a \
                --s2-req-id 8888888888888888 >/dev/null && {
            r=0
            if [ "$s" = boot-corrupt-trial-default ]; then
                $FX vars "$d/vars.fd" "$d/vars.fd.new" --set LoaderEntryDefault=auto-windows --oneshot gk3-android.conf \
                    >/dev/null && mv "$d/vars.fd.new" "$d/vars.fd" || r=1
            fi
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            ct_check "$s" "$d" gk3-android.conf || r=1
            if [ "$s" = boot-corrupt-trial-default ]; then
                t "Windows 一次也没启动（复位后仍经 gk3-android.conf）" sh -c "! grep -q 'GK3-FAKE-WINDOWS' '$d/serial-1.txt'" || r=1
                vis "$d" LoaderEntryDefault auto-windows || r=1
            fi
            [ $r = 0 ]; } ;;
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
                   --log-has '^gk3boot: booting boot_a \(recovery\) via H2 '
                   --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
                # BCB、BCAB原样（check_misc的缺省），boot_streak不加，只有分派计数（why 3 = wipe）
                M=(--rec-streak 0 --rec-flags 1 --rec-events 0 --rec-dispatch 3:$k)
                # 交给recovery之前预置OneShot = LoaderEntrySelected（规格P6）；下一次开机systemd-boot读到就删
                act_run "$s" "$d" $k gk3-s1test.conf || r=1
            done
            C=(--kind linux --bootimg "$P/linux-a-rab.img" --slot a --event recovery_loop --streak 1 --force-normal-boot
               --log-has '^dispatch: action=recovery_loop why=wipe count=4 clear_bcb_first$'
               --log-has '^note: recovery_loop: the same BCB "boot-recovery" \(wipe\) went to the recovery 3 times without being cleared and the executor is unavailable \(.*not on the ESP .*\): cleared it, event recovery_loop, booting Android$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
            # 执行端不可用：入口自己清BCB、记recovery_loop（slot a、aux 3 = wipe）、计数清零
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
        say "migrate（S7c，§4.10）：分派开、记录没有迁移标记、BCB 里有一份存量 wipe → 只清不执行、置标记、照常启动"
        s1fresh "$d" "gk3.dispatch=1" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-bcb-wipe.bin" && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event bcb_dropped --streak 1
               --log-has '^dispatch: action=migrate why=wipe count=0$'
               --log-has '^note: migration \(§4.10\): first run with dispatch on; existing BCB "boot-recovery" \(wipe\) cleared, NOT executed; marker set \(dispatch_ver 1\)$'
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
            vis "$d" LoaderConfigTimeoutOneShot "(absent)" || r=1    # systemd-boot 读到后就删（boot.c:1623-1626）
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
        say "menu-fastboot：版本目录里的 fastboot.img 是测试 initramfs，menupick=fastboot → 执行端（why=fastboot）；预置 OneShot；misc 不变"
        s1fresh "$d" "gk3.menupick=fastboot" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --fastboot-img "$P/initramfs-exe.cpio.gz" && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            t "ESP 日志：菜单项里有刷机模式，menupick=fastboot" sh -c "
                grep -q '^menu: items android fastboot other poweroff ' '$d/log-1.txt' &&
                grep -q '^menu: gk3\.menupick=fastboot\$' '$d/log-1.txt'" || r=1
            t "ESP 日志：进执行端 why=fastboot，不扣 tries、不计 boot_streak" \
                grep -q '^note: executor: why=fastboot slot=_a (kernel boot_a); tries NOT decremented, boot_streak NOT counted$' "$d/log-1.txt" || r=1
            t "ESP 日志：交接之前 LoaderEntryOneShot = LoaderEntrySelected（规格 P6），之后才交接" python3 - "$d/log-1.txt" <<'EOF'
import sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
a = L.index("oneshot: LoaderEntryOneShot=gk3-s1test.conf (LoaderEntrySelected) written before the executor (read back OK)")
b = next(i for i, x in enumerate(L) if x.startswith("gk3boot: booting the executor (why=fastboot) with boot_a's kernel via H2 "))
assert a < b, (a, b)
EOF
            [ $? = 0 ] || r=1
            t "执行端起来了：boot_a 的内核与 dtb + 版本目录里的 fastboot.img（initrd 标记），执行端的 cmdline" \
                python3 - "$d/serial-1.txt" "$IMARK_EXE" "gk3boot-dtb-a-$RUN" <<'EOF'
import sys
S = [x.strip() for x in open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()]
assert "GK3-INIT initrd_marker=" + sys.argv[2] in S, "initrd 不是 fastboot.img"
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
            # 菜单里选的刷机模式：不碰 BCB、不扣 tries、不计 boot_streak，记录原样写回
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    menu-fastboot-bad)
        say "menu-fastboot-bad：版本目录里的 fastboot.img 不是 gzip，menupick=fastboot → fail-open（不启动 Android）→ 串口按键选关机"
        { printf 'not a gzip cpio'; head -c 4096 /dev/zero; } > "$P/fastboot-bad.img"
        s1fresh "$d" "gk3.menupick=fastboot" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --fastboot-img "$P/fastboot-bad.img" && {
            r=0
            # menupick 用在了按键菜单上，fail-open 菜单会画出来。按键菜单的 "menu: items" 不上串口（动作模式），串口上
            # 这一行只出现在 fail-open 菜单之前：敲键的时机同 failopen-keys
            Q=(--inject-on "menu: items " --inject $'\e[A\r' --inject-delay 5 --timeout 120)
            s1_run "$s" "$d" 1 || r=1
            t "ESP 日志：menupick=fastboot → 准备执行端失败 → fail-open → 选关机，依次出现" python3 - "$d/log-1.txt" <<'EOF2'
import re, sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
def at(p):
    return next(i for i, x in enumerate(L) if re.match(p, x))
a = at(r"^menu: gk3\.menupick=fastboot$")
b = at(r"^!! FAIL-OPEN at executor: .*fastboot\.img: not a gzip cpio ")
c = at(r"^fail-open: picked poweroff$")
d = at(r"^gk3boot\.result=poweroff \(fail-open: power off\) ")
assert a < b < c < d, (a, b, c, d)
assert not [x for x in L if "booting Android instead" in x]
EOF2
            [ $? = 0 ] || r=1
            t "QEMU 是 gk3boot 关的机（不是超时）" grep -q '^# qemu exit=0 ' "$d/serial-1.txt" || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-' '$d/serial-1.txt'" || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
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
    failopen-menu)
        say "failopen-menu：两个 boot_x 都损坏、没有执行端 → fail-open 菜单（menupick=poweroff）→ 关机；不复位、不写 OneShot"
        s1fresh "$d" "gk3.menupick=poweroff" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-both-ok.bin" \
            --corrupt-a --corrupt-b && {
            Q=()
            C=(--kind failopen --stage decision --decision "boot slot=_a active=_a fallback=0"
               --log-has '^note: boot_a content error .*: _a marked unbootable, event boot_corrupt \(aux 2\); selected again: boot slot=_b '
               --log-has '^note: boot_b content error too .*: _b marked unbootable, event boot_corrupt \(aux 2\); neither slot is bootable$'
               --log-has '^!! FAIL-OPEN at decision: noslot: the executor \(why=noslot\) is unavailable: .*fastboot\.img: not on the ESP'
               --log-has '^menu: items android other poweroff ')
            M=(--unchanged)
            act_run "$s" "$d" 1; } ;;
    failopen-trial)
        say "failopen-trial：试启动版本 0.4.1 遇到 VAB 合并中、_b 不可启动、没有执行端 → fail-open，标试启动失败（aux 4）；"
        say "  menupick=android → 冷复位 → 第一级加载当前版本（它同样 fail-open，停下）"
        s1fresh "$d" "gk3.menupick=android" --s2-dir 0.4.1=real --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-merging.bin" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-trial 0.4.1 --s2-state pending --s2-left 3 --s2-slot b \
                --s2-req-id 9999999999999999 >/dev/null && {
            r=0
            Q=(--stop-on "gk3boot.result=fail-open stage=decision dir=$V trial=0" --stop-delay 1)
            s1_run "$s" "$d" 1 || r=1
            t "第 1 次（试启动版本 0.4.1，gk3.trial=1）fail-open" \
                grep -q '^gk3boot.result=fail-open stage=decision dir=0.4.1 trial=1 ' "$d/serial-1.txt" || r=1
            t "  标试启动失败（aux 4）并写回" \
                grep -q '^fail-open: trial version 0.4.1 marked failed (event s2_trial_failed, aux 4)' "$d/serial-1.txt" || r=1
            # 试启动版本（动作模式）选项解析完就预置了 OneShot（规格 9.2）：重试之前值还在，不再写
            t "  fail-open 菜单：menupick=android → OneShot 已是 LoaderEntrySelected，不再写（规格 P6、9.2）→ 冷复位" \
                python3 - "$d/serial-1.txt" <<'EOF'
import sys
L = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
a = L.index("fail-open: gk3.menupick=android")
b = L.index("oneshot: LoaderEntryOneShot=gk3-s1test.conf (LoaderEntrySelected) already written in this run, not "
            "written again before the retry")
c = next(i for i, x in enumerate(L) if x.startswith("fail-open: start Android again: ResetSystem(EfiResetCold)"))
assert a < b < c, (a, b, c)
EOF
            [ $? = 0 ] || r=1
            $FX esp-get "$d/disk.img" "$d/manifest.json" "$(sort -V "$d/newlogs-1.txt" | head -1)" "$d/log-1a.txt" || r=1
            t "  ESP 日志（第 1 次）：试启动版本选项解析完就预置了 OneShot（规格 9.2）" \
                grep -q '^oneshot: LoaderEntryOneShot=gk3-s1test\.conf (LoaderEntrySelected) written before the rest of this boot (trial version) (read back OK)$' "$d/log-1a.txt" || r=1
            t "第 2 次：第一级加载当前版本（gk3.trial=0）" sh -c "
                grep -q '^gk3boot.result=fail-open stage=decision dir=$V trial=0 ' '$d/serial-1.txt' &&
                test \$(grep -c '^!! FAIL-OPEN at decision: merging: the executor (why=merging) is unavailable' '$d/serial-1.txt') = 2" || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-' '$d/serial-1.txt'" || r=1
            # LoaderEntryOneShot 的终态不判：第二次开机同样选 android、预置、复位，停下时走到哪一步不定
            # 只有试启动的标记：left 3→2（第一级）再到 0、state failed、事件 s2_trial_failed（_b，aux 4）；BCB / BCAB / VAB 不动
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-events 1 \
                --rec-event s2_trial_failed:b:4 --s2 state=failed --s2 trial=0.4.1 --s2 left=0 --s2 cur="$V" || r=1
            [ $r = 0 ]; } ;;
    failopen-idle)
        say "failopen-idle：fail-open 不给 menupick → 300 秒没有输入 → 由 gk3boot 关机（规格 8.4 第 7 步）"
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
        say "  → 串口按键选关机 → 关机之前撤销这次预置的 OneShot（规格 P6、8.6）"
        { printf 'MZ'; head -c 65536 /dev/zero; } > "$P/notpe.bin"
        $FX mkbootimg --kernel "$P/notpe.bin" --ramdisk "$P/initramfs.cpio.gz" --dtb "$P/dtb-a.dtb" --cmdline "$CL_A" \
            --name notpe --out "$P/notpe.img" >/dev/null && \
        s1fresh "$d" "gk3.dispatch=1" --boot-a "$P/notpe.img" --boot-b "$P/notpe.img" \
            --misc "$P/misc-bcb-bootloader-migrated.bin" --fastboot-img "$P/initramfs-exe.cpio.gz" && {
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
            t "动作模式：fail-open 菜单选定之后不再往屏幕上打字（规格 8.12；ESP 日志里照样有）" \
                sh -c "! grep -q '^fail-open: picked\|^gk3boot.result=poweroff' '$d/serial-1.txt'" || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-' '$d/serial-1.txt'" || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            # 进执行端之前清掉 BCB、记下分派（why=bootloader，第 1 次），之后交接失败；不扣 tries、不计 boot_streak
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --bcb-cleared --rec-streak 0 \
                --rec-flags 1 --rec-events 0 --rec-dispatch 1:1 || r=1
            [ $r = 0 ]; } ;;
    s1-cur)
        say "s1-cur：记录有当前版本 → 第一级加载它（指针文件指着 0.3.9 也不用）→ 动作模式启动 Android；版本块不变"
        # last_slot 事先就是 a：第二级照样写它，版本块应逐字节不变（规格 12.1）
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir "$V=real" --s2-dir 0.3.9=print --current 0.3.9 && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur "$V" --s2-last a >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            # 分派缺省开、记录没有迁移标记：首跑迁移（留一份日志）
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --streak 1 \
                --load-options "$(s1opts "" "$V" 0)" --log-has '^dispatch: action=migrate ' \
                --bootimg "$P/linux-a.img" --slot a --event none \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 1 --rec-flags 1 \
                --rec-events 1 --rec-event migrated:-:1 --s2-unchanged --s2 cur="$V" --s2 state=none --s2 last=1 || r=1
            [ $r = 0 ]; } ;;
    s1-options)
        say "s1-options：测试条目带 gk3.slot=b 与伪造的 gk3.trial=1 → gk3.slot=b 原样转交，伪造的键被去掉"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --s2-dir 0.4.0=real \
            --s1-options "gk3.slot=b gk3.trial=1 $S1OBS" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur 0.4.0 >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode observe \
                --bootimg "$P/linux-b.img" --slot b --event forced --decision "boot slot=_a active=_a fallback=0" \
                --load-options "$(s1opts "gk3.slot=b $S1OBS" 0.4.0 0)" \
                --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    s1-trial-ok)
        say "s1-trial-ok：登记文件 → 采纳、left 3→2、写回 → 试启动版本 0.4.1（gk3.trial=1）"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.4.0=print --s2-dir 0.4.1=real --current 0.4.0 --trial 0.4.1,a,3,1111111111111111 \
            --s1-options "$S1OBS" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur 0.4.0 >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            s1_obs "$s" "$d" 1 0.4.1 1 || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-events 0 \
                --s2 state=pending --s2 left=2 --s2 slot=a --s2 req=1111111111111111 --s2 trial=0.4.1 \
                --s2 cur=0.4.0 || r=1
            # 观察模式不预置 OneShot（规格 9.2 只对动作模式）
            t "观察模式：ESP 日志里没有 oneshot: 行" sh -c "! grep -q '^oneshot: ' '$d/log-1.txt'" || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            [ $r = 0 ]; } ;;
    s1-trial-action)
        say "s1-trial-action：同 s1-trial-ok 但是动作模式 → 试启动版本 0.4.1 选项解析完就预置 OneShot（规格 9.2）"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.4.0=print --s2-dir 0.4.1=real --current 0.4.0 --trial 0.4.1,a,3,1111111111111111 && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur 0.4.0 >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            # _a 已成功、不扣 tries：只因为是试启动而预置；首跑迁移留一份日志
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --streak 1 \
                --load-options "$(s1opts "" 0.4.1 1)" --log-has '^dispatch: action=migrate ' \
                --log-has '^oneshot: LoaderEntryOneShot=gk3-android\.conf \(LoaderEntrySelected\) written before the rest of this boot \(trial version\) \(read back OK\)$' \
                --bootimg "$P/linux-a.img" --slot a --event none \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 1 --rec-flags 1 \
                --rec-events 1 --rec-event migrated:-:1 \
                --s2 state=pending --s2 left=2 --s2 slot=a --s2 req=1111111111111111 --s2 trial=0.4.1 \
                --s2 cur=0.4.0 --s2 last=1 || r=1
            vis "$d" LoaderEntryOneShot gk3-android.conf || r=1
            [ $r = 0 ]; } ;;
    s1-trial-repeat)
        say "s1-trial-repeat：同一 id 的登记已采纳（left 2）→ 不重新采纳，left 2→1"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.4.0=print --s2-dir 0.4.1=real --current 0.4.0 --trial 0.4.1,a,3,1111111111111111 \
            --s1-options "$S1OBS" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur 0.4.0 --s2-trial 0.4.1 --s2-state pending \
                --s2-left 2 --s2-slot a --s2-req-id 1111111111111111 >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            s1_obs "$s" "$d" 1 0.4.1 1 || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-events 0 \
                --s2 state=pending --s2 left=1 --s2 req=1111111111111111 --s2 trial=0.4.1 || r=1
            [ $r = 0 ]; } ;;
    s1-trial-same)
        say "s1-trial-same：登记版本 = 当前版本 0.4.0 → 只记 id、不试启动"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.4.0=real --current 0.4.0 --trial 0.4.0,b,3,2222222222222222 --s1-options "$S1OBS" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur 0.4.0 >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            s1_obs "$s" "$d" 1 0.4.0 0 || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-events 0 \
                --s2 state=none --s2 left=0 --s2 slot=any --s2 req=2222222222222222 --s2 trial= --s2 cur=0.4.0 || r=1
            [ $r = 0 ]; } ;;
    s1-trial-return)
        say "s1-trial-return：试启动版本立即返回 → 同一次开机标失败（事件 15 aux 3）、改加载当前版本"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.4.0=real --s2-dir 0.4.1=return --current 0.4.0 --trial 0.4.1,a,3,3333333333333333 \
            --s1-options "$S1OBS" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur 0.4.0 >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            t "串口：先加载了试启动版本 0.4.1（gk3.trial=1），它返回了" \
                grep -qF "$(fake_line return 0.4.1 "$(s1opts "$S1OBS" 0.4.1 1)")" "$d/serial-1.txt" || r=1
            s1_obs "$s" "$d" 1 0.4.0 0 trial_returned || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-events 1 \
                --rec-event s2_trial_failed:a:3 --s2 state=failed --s2 left=0 --s2 trial=0.4.1 \
                --s2 req=3333333333333333 --s2 cur=0.4.0 || r=1
            [ $r = 0 ]; } ;;
    s1-trial-reset)
        say "s1-trial-reset：试启动版本立即冷复位 → 3 次后改用当前版本；第 5、6 次仍是当前版本、失败的版本留在记录里"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.4.0=real --s2-dir 0.4.1=reset --current 0.4.0 --trial 0.4.1,a,3,4444444444444444 \
            --s1-options "$S1OBS" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur 0.4.0 >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            # 第 1–4 次开机在同一次 QEMU 里（假第二级冷复位 = 真复位）
            s1_run "$s" "$d" 1 || r=1
            t "第 1–3 次开机都加载试启动版本 0.4.1（gk3.trial=1），共 3 次" \
                test "$(grep -cF "$(fake_line reset 0.4.1 "$(s1opts "$S1OBS" 0.4.1 1)")" "$d/serial-1.txt")" = 3 || r=1
            t "假第二级一共只起了 3 次" test "$(grep -c 'GK3-FAKE-S2 reset dir=' "$d/serial-1.txt")" = 3 || r=1
            s1_obs "$s" "$d" 1 0.4.0 0 trial_exhausted || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-events 1 \
                --rec-event s2_trial_failed:a:1 --s2 state=failed --s2 left=0 --s2 trial=0.4.1 \
                --s2 req=4444444444444444 --s2 cur=0.4.0 || r=1
            for k in 2 3; do
                s1_run "$s" "$d" $k || r=1
                no_fake "$d/serial-$k.txt" || r=1
                s1_obs "$s" "$d" $k 0.4.0 0 || r=1
                python3 qemu/check_misc.py "$d/misc-before-$k.bin" "$d/misc-after-$k.bin" --unchanged || r=1
            done
            [ $r = 0 ]; } ;;
    s1-trial-missing)
        say "s1-trial-missing：登记的版本目录 0.4.2 不存在 → 立即标失败（事件 15 aux 5）、加载当前版本"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.4.0=real --current 0.4.0 --trial 0.4.2,b,3,5555555555555555 --s1-options "$S1OBS" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur 0.4.0 >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            s1_obs "$s" "$d" 1 0.4.0 0 trial_missing || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-events 1 \
                --rec-event s2_trial_failed:b:5 --s2 state=failed --s2 left=0 --s2 trial=0.4.2 --s2 slot=b \
                --s2 req=5555555555555555 --s2 cur=0.4.0 || r=1
            [ $r = 0 ]; } ;;
    s1-trial-nowrite)
        say "s1-trial-nowrite：记录所在扇区写不进去 → 这次不试启动；没有当前版本、没有指针 → 扫描跳过试启动版本 0.4.1"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.4.1=print --s2-dir 0.4.0=real --trial 0.4.1,a,3,6666666666666666 --s1-options "$S1OBS" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-trial 0.4.1 --s2-state pending --s2-left 2 \
                --s2-slot a --s2-req-id 6666666666666666 >/dev/null && {
            r=0
            # misc 在 LBA 34 起，GK3 记录在 misc+8 KiB = LBA 50–53：只让写失败，读照常。
            # 规则在第一次写时生效，之后对这个扇区的所有请求都起作用，所以要用 iotype 限定为写
            printf '[inject-error]\nevent = "write_aio"\niotype = "write"\nerrno = "5"\nsector = "50"\n' > "$d/blkdebug.cfg"
            Q=(--machine-opts acpi=off --blkdebug "$d/blkdebug.cfg")
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            s1_obs "$s" "$d" 1 0.4.0 0 trial_nowrite,no_cur,scan || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    s1-nowrite-failed|s1-failed-adopt)
        if [ "$s" = s1-nowrite-failed ]; then
            say "s1-nowrite-failed：记录里 0.4.1 试启动已失败、没有当前版本与指针；新登记 0.4.2，记录写不进去 → 不试 0.4.2；"
            say "  扫描按读到的记录跳过失败的 0.4.1、按没被采纳跳过 0.4.2 → 加载 0.3.9"
        else
            say "s1-failed-adopt（s1-nowrite-failed 的对照，记录写得进去）：采纳 0.4.2、覆盖失败的 0.4.1 → 试启动 0.4.2"
        fi
        # 0.4.1 是立即冷复位的假第二级：经扫描加载了它，每次开机都会重复（评审 A2）
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.3.9=print --s2-dir 0.4.1=reset --s2-dir 0.4.2=print --trial 0.4.2,a,3,8888888888888888 && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-trial 0.4.1 --s2-state failed --s2-left 0 \
                --s2-slot a --s2-req-id 7777777777777777 >/dev/null && {
            r=0
            Q=(--timeout 120)
            if [ "$s" = s1-nowrite-failed ]; then
                # 同 s1-trial-nowrite：GK3 记录在 LBA 50–53，只让写失败
                printf '[inject-error]\nevent = "write_aio"\niotype = "write"\nerrno = "5"\nsector = "50"\n' > "$d/blkdebug.cfg"
                Q+=(--blkdebug "$d/blkdebug.cfg")
            fi
            s1_run "$s" "$d" 1 || r=1
            t "失败的 0.4.1 一次也没加载" sh -c "! grep -q 'GK3-FAKE-S2 reset dir=' '$d/serial-1.txt'" || r=1
            t "假第二级只起了一次" test "$(grep -c 'GK3-FAKE-S2 [a-z]* dir=' "$d/serial-1.txt")" = 1 || r=1
            if [ "$s" = s1-nowrite-failed ]; then
                t "加载 0.3.9（gk3.s1why=trial_nowrite,no_cur,scan）" \
                    grep -qF "$(fake_line print 0.3.9 "$(s1opts "" 0.3.9 0 trial_nowrite,no_cur,scan)")" "$d/serial-1.txt" || r=1
                python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            else
                t "试启动 0.4.2（gk3.trial=1）" \
                    grep -qF "$(fake_line print 0.4.2 "$(s1opts "" 0.4.2 1)")" "$d/serial-1.txt" || r=1
                python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-events 0 \
                    --s2 state=pending --s2 left=2 --s2 slot=a --s2 req=8888888888888888 --s2 trial=0.4.2 --s2 cur= || r=1
            fi
            [ $r = 0 ]; } ;;
    s1-norecord-pointer)
        say "s1-norecord-pointer：记录全零 → 按指针文件加载 0.4.0（gk3.s1why=no_cur,pointer），版本更高的 0.5.0 不经扫描加载；"
        say "  第二级（动作模式）重建记录、记事件 16 s2_fallback（aux = no_cur|pointer = 0x9）"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.4.0=real --s2-dir 0.5.0=print --current 0.4.0 && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --zero-rec >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --streak 1 \
                --load-options "$(s1opts "" 0.4.0 0 no_cur,pointer)" \
                --log-has '^gk3rec: event s2_fallback \(aux 0x9, gk3\.s1why=no_cur,pointer\)$' \
                --bootimg "$P/linux-a.img" --slot a --event none \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 1 --rec-flags 1 \
                --rec-events 2 --rec-has-event s2_fallback:-:9 --rec-event migrated:-:1 --s2 cur= --s2 last=1 || r=1
            [ $r = 0 ]; } ;;
    s1-norecord-scan)
        say "s1-norecord-scan：记录全零、没有指针文件 → 目录扫描按版本降序：0.10.0 先于 0.9.0"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.9.0=print --s2-dir 0.10.0=real --s1-options "$S1OBS" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --zero-rec >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            s1_obs "$s" "$d" 1 0.10.0 0 no_cur,scan || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    s1-record-newer)
        say "s1-record-newer：记录的版本号是 2 + 登记文件 → 不重建、不写、不读版本块，按指针文件加载；misc 逐字节不变"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.4.0=real --s2-dir 0.4.1=print --current 0.4.0 --trial 0.4.1,a,3,7777777777777777 \
            --s1-options "$S1OBS" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur 0.4.1 --rec-version 2 >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            s1_obs "$s" "$d" 1 0.4.0 0 no_cur,pointer || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    s1-none)
        say "s1-none：没有任何版本目录 → 第一级写 LoaderConfigTimeoutOneShot=menu-force → 冷复位 → systemd-boot 停在菜单上"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && {
            r=0
            # 第一级等 10 秒再复位；复位后菜单不倒计时，不会自己结束：看到那一行后再等 30 秒
            Q=(--stop-on "Restarting into the boot menu in 10 s" --stop-delay 30)
            s1_run "$s" "$d" 1 || r=1
            t "第一级说了没有可用的第二级" grep -qF 'gk3boot: no usable boot program under \EFI\gk3boot\' "$d/serial-1.txt" || r=1
            t "  一个版本都没试过：另起一行说明找到几个版本目录、记录是否有效与原因" \
                grep -qE '^  nothing to try: 0 version directories found, none usable; GK3 record invalid; no_cur' "$d/serial-1.txt" || r=1
            t "外层支持 LoaderConfigTimeoutOneShot：写变量、10 秒后复位" \
                grep -q '^Restarting into the boot menu in 10 s' "$d/serial-1.txt" || r=1
            t "第一级只跑了一次（复位后外层没有再启动它）" \
                test "$(grep -c 'gk3boot: no usable boot program' "$d/serial-1.txt")" = 1 || r=1
            t "之后什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE' '$d/serial-1.txt'" || r=1
            t "复位后 systemd-boot 画了菜单、没有倒计时（变量 menu-force）" python3 - "$d/serial-1.txt" <<'EOF'
import sys
s = open(sys.argv[1], "rb").read().decode("utf-8", "replace")
after = s.split("Restarting into the boot menu in 10 s")[1].split("# STOPPED")[0]
assert "Android" in after, "菜单没画出来"
assert "Boot in" not in after, "还在倒计时"
EOF
            [ $? = 0 ] || r=1
            vis "$d" LoaderConfigTimeoutOneShot "(absent)" || r=1    # systemd-boot 读到后就删（boot.c:1623-1626）
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    legacy-migrate)
        say "legacy-migrate：0.3.0 布局照 postinstall 迁移 → 改写的旧条目 gk3boot-android-a.conf → 第一级 → 新第二级 0.4.1 试启动"
        legacy_ok && fresh "$d" --layout legacy --legacy-efi "$LEGACY" --migrate 0.4.1=real \
            --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && {
            r=0
            Q=(--machine-opts acpi=off)
            echo "迁移后的 ESP："
            python3 - "$d/manifest.json" "$d" <<'EOF'
import json, os, subprocess, sys
m = json.load(open(sys.argv[1]))
esp = next(p for p in m["parts"] if p["name"] == "esp")
img = "%s@@%d" % (m["disk"], esp["first"] * 512)
env = dict(os.environ, MTOOLS_SKIP_CHECK="1")
def cat(p):
    r = subprocess.run(["mtype", "-i", img, "::/" + p], capture_output=True, env=env)
    return r.stdout.decode() if r.returncode == 0 else None
ls = subprocess.run(["mdir", "-b", "-i", img, "::/loader/entries"], capture_output=True, text=True, env=env).stdout.split()
names = sorted(x.rsplit("/", 1)[-1] for x in ls)
print("  条目：%s" % names)
a, b = cat("loader/entries/gk3boot-android-a.conf"), cat("loader/entries/gk3boot-android-b.conf")
ok = True
for slot, t in (("a", a), ("b", b)):
    want = ("title      Android\nsort-key   0gk3\nefi        /EFI/gk3boot/gk3boot.efi\n"
            "options    gk3.observe=0 gk3.hint=%s gk3.dispatch=1\n" % slot)
    print("  %s gk3boot-android-%s.conf：efi 行改为第一级、version 行删去、其余逐字节保留" % ("✓" if t == want else "✗", slot))
    ok &= t == want
for n in ("gk3boot-android-b+0-3.conf",):
    print("  %s 计数用完的 %s 已改名" % ("✓" if n not in names else "✗", n))
    ok &= n not in names
print("  %s current = 0.3.0（目标槽旧入口条目 efi 行所指的版本）" % ("✓" if cat("EFI/gk3boot/current") == "0.3.0\n" else "✗"))
ok &= cat("EFI/gk3boot/current") == "0.3.0\n"
sys.exit(0 if ok else 1)
EOF
            [ $? = 0 ] || r=1
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            # 新第二级（动作模式、分派开）：记录是第一级采纳登记时新建的，没有迁移标记 → 首跑迁移（留一份日志）
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action \
                --streak 1 --bootimg "$P/linux-a.img" --slot a --event none \
                --load-options "$(s1opts "$LEGACY_OPTS" 0.4.1 1)" \
                --log-has '^mode: action dispatch=on ' --log-has '^dispatch: action=migrate ' \
                --log-has '^oneshot: LoaderEntryOneShot=gk3boot-android-a\.conf \(LoaderEntrySelected\) written before the rest of this boot \(trial version\) \(read back OK\)$' \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 1 --rec-flags 1 \
                --rec-events 1 --rec-event migrated:-:1 --s2 state=pending --s2 left=2 --s2 slot=a \
                --s2 trial=0.4.1 --s2 cur= --s2 req=00000000000000a1 --s2 last=1 || r=1
            # 试启动（规格 9.2）：外层这次给的条目 ID 是改写过的旧条目
            vis "$d" LoaderEntryOneShot gk3boot-android-a.conf || r=1
            [ $r = 0 ]; } ;;
    legacy-trial-reset|legacy-trial-reset-scan)
        if [ "$s" = legacy-trial-reset ]; then nc=(); why=pointer
        else nc=(--migrate-no-current); why=scan; fi
        say "$s：迁移后新第二级立即冷复位 → 第 1–3 次加载它，第 4–6 次按${why}加载真实的 0.3.0；失败的版本留在记录里"
        legacy_ok && fresh "$d" --layout legacy --legacy-efi "$LEGACY" --migrate 0.4.1=reset "${nc[@]}" \
            --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            t "第 1–3 次开机加载新第二级 0.4.1（gk3.trial=1，经改写的旧条目，options 保留），共 3 次" \
                test "$(grep -cF "$(fake_line reset 0.4.1 "$(s1opts "$LEGACY_OPTS" 0.4.1 1)")" "$d/serial-1.txt")" = 3 || r=1
            t "假第二级一共只起了 3 次" test "$(grep -c 'GK3-FAKE-S2 reset dir=' "$d/serial-1.txt")" = 3 || r=1
            # 第 4 次：次数用完 → 0.3.0（不传 androidboot.gk3boot.s1；分派开关来自保留的 options：首跑迁移，留一份日志）
            s1_boot "$s" "$d" 1 --version 0.3.0 --kind linux --mode action --entry gk3boot-android-a.conf \
                --dispatch-default 0 --streak 1 \
                --bootimg "$P/linux-a.img" --slot a --event none \
                --load-options "$(s1opts "$LEGACY_OPTS" 0.3.0 0 "trial_exhausted,no_cur,$why")" \
                --log-has '^mode: action dispatch=on ' --log-has '^dispatch: action=migrate ' \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 1 --rec-flags 1 \
                --rec-events 2 --rec-event migrated:-:1 --s2 state=failed --s2 left=0 --s2 trial=0.4.1 --s2 cur= \
                --s2 req=00000000000000a1 || r=1
            # 冒充新 HAL 的收尾（via_s1 为假，不提交）：删登记文件，开机完成清 boot_streak。新 HAL 还会删掉失败的 0.4.1
            # 目录（规格 6.3 第 4 步 b），这里保留它，以核对第一级的扫描会跳过它
            $FX esp-rm "$d/disk.img" "$d/manifest.json" EFI/gk3boot/trial >/dev/null || r=1
            for k in 2 3; do
                $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 >/dev/null || r=1
                s1_run "$s" "$d" $k || r=1
                no_fake "$d/serial-$k.txt" || r=1
                s1_boot "$s" "$d" $k --version 0.3.0 --kind linux --mode action --entry gk3boot-android-a.conf \
                    --dispatch-default 0 --streak 1 --no-log --bootimg "$P/linux-a.img" --slot a --event none \
                    --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
                t "#$k 0.3.0 收到的选项：no_cur,$why（0.3.0 正常路径不写日志，从串口里看不到；这里只看第一级没有再试 0.4.1）" \
                    sh -c "! grep -q 'gk3.ver=0.4.1' '$d/serial-$k.txt'" || r=1
                python3 qemu/check_misc.py "$d/misc-before-$k.bin" "$d/misc-after-$k.bin" --rec-streak 1 --rec-flags 1 \
                    --s2-unchanged --s2 state=failed --s2 trial=0.4.1 || r=1
            done
            [ $r = 0 ]; } ;;
    visor-boot)
        say "visor-boot：外层 Visor，boot.conf (b)（只有 Android）→ 不出菜单 → gk3-android → 第一级 → 第二级 → Android；"
        say "  #2 版本目录里换成打印 LoaderEntrySelected 的假程序 → 条目 ID 是 gk3-android"
        # last_slot 事先就是 a：第二级照样写它，版本块应逐字节不变（同 s1-cur）
        visor_ok && vfresh "$d" b --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-last a >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --streak 1 \
                --load-options "$(s1opts "" "$V" 0)" --log-has '^dispatch: action=migrate ' \
                --bootimg "$P/linux-a.img" --slot a --event none \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 1 --rec-flags 1 \
                --rec-events 1 --rec-event migrated:-:1 --s2-unchanged --s2 cur="$V" --s2 state=none --s2 last=1 || r=1
            vlog "$d" 1 && python3 qemu/check_visor.py "$d/visor-1.log" 1 '1+^config: default=gk3-android is entry 0$' \
                '1+^main: autoboot - skipping menu, booting directly$' '1-^main: entering menu loop' \
                '1+^boot: is_pe=1 size=[0-9]+ kernel=\\EFI\\gk3boot\\gk3boot\.efi$' || r=1
            # #2：gk3-fake-android.efi 打印 LoaderEntrySelected 与收到的 LoadOptions 后关机
            $FX esp-put "$d/disk.img" "$d/manifest.json" "EFI/gk3boot/$V/gk3boot.efi" --file build/efi/gk3-fake-android.efi \
                >/dev/null || r=1
            Q=()
            s1_run "$s" "$d" 2 || r=1
            t "#2 Visor 写的 LoaderEntrySelected 是 gk3-android；第一级交来的 LoadOptions 同 #1" \
                grep -qF "GK3-FAKE-ANDROID booted entry=\"gk3-android\" load_options=\"$(s1opts "" "$V" 0)\"" "$d/serial-2.txt" || r=1
            python3 qemu/check_misc.py "$d/misc-before-2.bin" "$d/misc-after-2.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    visor-oneshot)
        say "visor-oneshot：外层 Visor，boot.conf (a)（有 Windows，autoboot=0），默认项设成 Windows，HAL 关机钩子写了 OneShot=gk3-android"
        say "  → 不出菜单启动 Android；试启动版本 0.4.1 遇到 boot_a 内容损坏 → 标失败、预置 OneShot、复位 → 仍不出菜单"
        say "  启动 gk3-android → 当前版本标 _a 不可启动、启动 _b"
        visor_ok && vfresh "$d" a --windows --s2-dir 0.4.1=real --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --misc "$P/misc-both-ok.bin" --corrupt-a && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-trial 0.4.1 --s2-state pending --s2-left 3 --s2-slot a \
                --s2-req-id 8888888888888888 >/dev/null && \
            $FX vars "$d/vars.fd" "$d/vars.fd.new" --set LoaderEntryDefault=windows-boot-manager --oneshot gk3-android \
                >/dev/null && mv "$d/vars.fd.new" "$d/vars.fd" && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            ct_check "$s" "$d" gk3-android || r=1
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
        say "visor-menu-force：外层 Visor，boot.conf (a)；没有任何版本目录 → 第一级写 LoaderConfigTimeoutOneShot=menu-force →"
        say "  复位 → Visor 显示菜单、不倒计时，什么都不启动"
        visor_ok && fresh "$d" --layout s1 --visor "$VISOR_EFI" --visor-conf a --windows \
            --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" && {
            r=0
            # 第一次开机 Visor 按 (a) 倒计时 5 秒后启动 gk3-android；第一级 10 秒后复位；复位后 Visor 的菜单不往串口打字、
            # 也不会自己结束：看到第一级那一行之后再等 30 秒
            Q=(--stop-on "Restarting into the boot menu in 10 s" --stop-delay 30)
            s1_run "$s" "$d" 1 || r=1
            t "第一级说了没有可用的第二级、写了变量、10 秒后复位" sh -c "
                grep -qF 'gk3boot: no usable boot program under \EFI\gk3boot\' '$d/serial-1.txt' &&
                grep -q '^Restarting into the boot menu in 10 s' '$d/serial-1.txt'" || r=1
            t "第一级只跑了一次（复位后 Visor 没有再启动它）" \
                test "$(grep -c 'gk3boot: no usable boot program' "$d/serial-1.txt")" = 1 || r=1
            # Visor 缺省不往串口打启动检查点（checkpoints=0），复位按固件加载外层的次数数；Visor 两次启动看下面的 boot.log
            t "复位后固件又加载了一次外层" test "$(grep -c 'BdsDxe: loading Boot0001 "' "$d/serial-1.txt")" = 2 || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE' '$d/serial-1.txt'" || r=1
            vlog "$d" 1 && python3 qemu/check_visor.py "$d/visor-1.log" 2 \
                '1+^main: entering menu loop$' '1+^main: menu closed$' \
                '2+^loader: LoaderConfigTimeoutOneShot applied - showing the menu$' '2+^main: entering menu loop$' \
                '2-^main: menu closed' '2-^main: booting entry' || r=1
            vis "$d" LoaderConfigTimeoutOneShot "(absent)" || r=1    # Visor 读到就删
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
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
echo "   串口与日志：build/qemu-boot/<场景>/serial[-<次>].log、boot-0.txt / log-<次>.txt"
case " ${RESULTS[*]} " in *=FAIL*) exit 1 ;; esac
exit 0
