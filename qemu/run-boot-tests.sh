#!/usr/bin/env bash
# gk3boot.efi（S5：观察模式 + 动作模式）的 QEMU 夹具测试（容器内；宿主上用 scripts/test-boot.sh 一键跑）。
#
#   bash qemu/run-boot-tests.sh [real linux-a … action-normal action-tries …]   默认全跑（没有真 boot.img 时跳过 real）
#
# 环境：BOOT_VERSION（gk3boot 版本串）、BOOTIMG（真 gaokun3 boot.img，可无）、GK3_TEST_KERNEL（通用 arm64 vmlinuz，可无 →
#       qemu/fetch-test-kernel.sh 从 Debian 取一份进 build/cache/）
#
# 每个场景都是：造夹具盘 → LoaderEntryOneShot=gk3boot-e4.conf → QEMU（AAVMF + systemd-boot 257.13）→ 收串口 →
# 盘前后比对（只准多出 \EFI\gk3boot\log\boot-*.txt）→ check_boot.py 判定。
#
#   real     boot_a = 真 gaokun3 boot.img（zboot 内核），实机 misc，条目 options 与上机 E4 完全相同（gk3.slot=a）：
#            决策、读盘、SHA1、cmdline 与实机 /proc/cmdline 逐字节对拍；交接后它在 virt 上一行也不打（没有 PL011 驱动，
#            zboot stub 也不出声 —— 走 systemd-boot 直连条目时同样如此），只能从 QEMU -d int 看 CPU 进了内核虚拟地址，45 秒后停掉
#   linux-a  boot_a = Debian 通用内核 + 测试 initramfs + 带标记的 QEMU dtb，实机 misc（_a 已成功）→ /init 打出 cmdline、
#            dtb 标记、initrd 标记 → 关机：DTB 表、LoadFile2、LoadOptions 三条通路都通。acpi=off：固件自己也装 DTB 表，要被盖掉
#   linux-b  misc 改成 _b 15/6 未成功 → 决策选 _b、"会扣 tries 6→5" 但观察模式不写（盘比对：misc 逐字节未变）；
#            boot_b 的 cmdline 超过 511 字节（头 + extra_cmdline 拼接）且带一个旧的 androidboot.slot_suffix（要被替换）
#   force-a  同 linux-b 的 misc，条目 options 加 gk3.slot=a → 决策照算照记，实际启动 _a（event=forced）
#   strictnx linux-a 换 AAVMF 的 strict-NX 固件（镜像保护最严的 edk2 配置）：缓冲区 LoadImage 的内核会不会被拒
#   espfull  linux-a + ESP 一个字节都不剩：建日志目录 VOLUME_FULL，记在屏幕上，照样交接（写日志失败不能挡启动）
#   badsha   boot_a 坏一个 kernel 字节（头里的 id 不变）→ SHA1(id) 不对 → fail-open：写日志、冷复位 → 下一次进默认直连条目
#   miscerr  QEMU blkdebug 让 misc 那段盘读出 EIO → fail-open，同上
#   （以上 8 个 = E4 那一轮，观察模式、经 OneShot 进入；fail-open 现在会写 OneShot 指向直连条目 <mid>-android-a.conf）
#
# 动作模式（README §11）：gk3boot 是【默认条目】gk3boot-android-<x>[+N].conf（sort-key 0gk3，loader.conf 的
# default "*-android-<x>.conf" 先命中它），不写 OneShot；同一块盘、同一个变量库连开几次，每次都比对 misc 前后（check_misc.py）：
#   action-normal    实机 misc（_a 已成功）→ 正常启动 _a；BCB / BCAB / VAB 逐字节不变，只多一份 GK3 记录（streak=1）；
#                    ESP 上没有新日志、屏幕上一行不打
#   action-tries     _b 15/3 未成功、"Android"从不标成功：第 1–3 次各扣 1（3→2→1→0，CRC 对），第 4 次落到 _a
#                    （event=fallback、记 GK3 事件、写一份日志），第 5 次仍在 _a 但不再重复记（没有新日志）
#   failopen-oneshot 默认条目 gk3boot-android-b+3.conf、boot_b 的 SHA1 坏 → 写 OneShot=<mid>-android-b.conf → 复位进直连条目；
#                    跑两次：OneShot 用过即删（变量库里查不到），第二次又回到 gk3boot（默认条目）、再 fail-open 一次；条目计数 +3→+2-1→+1-2
#   bcb-present      BCB = boot-recovery --wipe_data，分派关 → 照常启动 _a、BCB 原样；第一次记 BCB_IGNORED 事件 + 日志，第二次不重复
#   vab-merging      VAB 合并中、active 槽 _b 不可启动 → 不回落到 _a（守卫），fail-open 到 _b 的直连条目；misc 一个字节不变
#   bcb-dispatch     gk3.dispatch=1 + 已迁移的 GK3 记录 + wipe BCB，ESP 上没有执行端 → 记日志、照常启动、BCB 原样（不消费）
#   migrate          gk3.dispatch=1、没有迁移标记、存量 wipe BCB → 首跑迁移：只清不执行、置标记（§4.10）
#   exec-missing     同 bcb-dispatch，BCB 换成 bootonce-bootloader
#
# recovery放在boot里（BOARD_USES_RECOVERY_AS_BOOT）：boot_a的ramdisk多出first_stage_ramdisk/与system/bin/recovery：
#   rab-normal       动作模式、BCB空 → 正常启动，cmdline最后多一项androidboot.force_normal_boot=1；ESP零写入
#   rab-recovery     gk3.dispatch=1、已迁移记录、wipe BCB：#1–#3不加force_normal_boot启动boot_a（= recovery），BCB原样、
#                    不扣tries、不计boot_streak、分派计数1→3；#4同一份BCB第4次 → why=recovery_loop，ESP上没有执行端 →
#                    入口自己清BCB、记recovery_loop事件、计数清零，照常启动Android（带force_normal_boot）；
#                    #5再写同一份BCB ⇒ 从1数起，又交给recovery；#6冒充recovery做完清掉BCB → 正常启动
#
# S7c 执行端端到端（要 FBI_IMG / FBI_MODULES，见下面 need_exec；scripts/test-executor.sh 一键）：
#   exec-bootloader  BCB=bootonce-bootloader → 入口清 BCB、用 boot_a 的内核 + ESP 上的 fastboot.img 起执行端 → /init 起 gadget
#                    （dummy_udc）+ 真 gk3-fastbootd（TCP）→ 宿主 fastboot getvar all、reboot bootloader（守护进程写 BCB、
#                    退出码 0）→ 冷重启又进执行端 → getvar all、reboot → Android
#   exec-wipe        BCB=--wipe_data（已迁移）→ 执行端免确认擦 userdata / metadata → 重启 → Android；userdata 头 4 KiB 全零
#   exec-bootloop    已确认的 _a 连续 5 次没开机完成 → 执行端 why=bootloop → fastboot reboot → Android（ok_streak 清零）
#   exec-tools       gk3boot-tools.conf（gk3.action=fastboot，经 OneShot）→ 执行端；分派关 ⇒ reboot bootloader 原地重起（11）
#
# S15 双系统（README §16；ESP 上放假的 \EFI\Microsoft\Boot\bootmgfw.efi = gk3-fake-windows.efi，systemd-boot 据它生成
# auto-windows；两次 QEMU 之间用 fixture.py misc-set 冒充 Android 侧 —— HAL 开机完成清 streak、Parts 的请求、on shutdown）：
#   dual-preset   LoaderEntryDefault=auto-windows：#1 菜单里选 Android（OneShot）→ 入口预置 OneShot=*-android-a.conf → Android；
#                 #2 "Android 里重启"（不动变量）→ 预置的 OneShot 把它带回 Android；#3 "Android 里关机"（clean_poweroff）→
#                 冷开机经预置进入口 → 先清标记再 OneShot=auto-windows → 复位 → Windows；#4 再冷开机 → 直接 Windows（入口不跑）
#   dual-next     默认 Android、记录里 next=windows：#1 → Windows 一次（标记先清）；#2 冷开机 → Android（一次性）
#   dual-pending  next=windows 但 _b 是 OTA 后的新槽（tries 计数中）= Android 待办 → 作废（intent_dropped）、照常启动 _b、扣 tries
#   dual-setdef   LoaderEntryDefault 是 gk3boot 条目的精确 id（不合法）+ set_default=windows + 有 gk3-windows.conf：
#                 #1 删掉 → 改写成 gk3-windows.conf → 预置 → Android；#2 set_default=android → 删变量、不预置；
#                 #3 冷开机 → loader.conf 默认 → 入口 → Android
#   dual-sdmenu   next=sdboot-menu（+ clean_poweroff）→ 清掉、返回 EFI_SUCCESS → systemd-boot 停在菜单上（不启动任何东西）
# 启动菜单（efi/boot/menu.c；QEMU 里没有 PMIC 按不了音量键，用 gk3.menupick 当作选了某一项）：
#   menu-windows  选 Windows → 入口直接链式加载 bootmgfw（不写 OneShot、不复位）→ 假 Windows 起来一次
#   menu-poweroff 选关机 → 什么都不启动、QEMU 自己关掉
#
# 两级加载（第一级 efi/stage1/stage1.c；fixture.py mkdisk --layout s1|legacy）。外层 systemd-boot → 条目 → 第一级
# → 版本目录里的第二级。第二级用本次构建的 gk3boot.efi（real）或假第二级 qemu/fake-s2.c（print / return / reset：
# 先在串口上打出自己所在的目录与收到的 LoadOptions）。用真第二级的场景大多让它跑观察模式（测试条目 gk3-s1test.conf
# 带 gk3.observe=1）：它不写 misc，misc 的变化就只来自第一级，而它的 ESP 日志里有第一级交来的 load_options。
#   s1-cur              记录有当前版本 → 加载它（指针文件指着别的版本也不用）→ 动作模式启动 Android；版本块不变
#   s1-options          测试条目带 gk3.slot=b 与伪造的 gk3.trial=1 → 原样转交 gk3.slot=b，伪造的键被去掉
#   s1-trial-ok         登记文件 → 采纳、left 3→2、记录写回 → 试启动版本（gk3.trial=1）
#   s1-trial-repeat     同一 id 已采纳 → 不重新采纳，只扣次数 2→1
#   s1-trial-same       登记版本 = 当前版本 → 只记 id、不试启动
#   s1-trial-return     试启动版本立即返回 → 同一次开机标失败（事件 15 aux 3）、改加载当前版本（gk3.s1why=trial_returned）
#   s1-trial-reset      试启动版本立即冷复位 → 3 次后（left 用完，事件 15 aux 1）改用当前版本；第 5、6 次仍是当前版本，
#                       记录里的失败版本不变
#   s1-trial-missing    登记的版本目录不存在 → 立即标失败（事件 15 aux 5）
#   s1-trial-nowrite    记录所在扇区写不进去（blkdebug）→ 这次不试启动；没有当前版本、没有指针 → 目录扫描跳过试启动版本
#   s1-norecord-pointer 记录全零 → 按指针文件加载（gk3.s1why=no_cur,pointer），不扫描
#   s1-norecord-scan    记录全零、没有指针 → 目录扫描按版本降序（0.10.0 > 0.9.0）
#   s1-record-newer     记录的版本号是 2（以后的格式）+ 登记文件 → 不重建、不写，按指针文件加载；misc 逐字节不变
#   s1-none             没有任何版本目录 → LoaderConfigTimeoutOneShot=menu-force → 冷复位 → systemd-boot 停在菜单上
# legacy-*（0.3.0 布局，第二级是 v0.3.0 发布版：GK3_LEGACY_EFI 或 build/cache/legacy/）：
#   legacy-migrate          旧入口条目（含计数用完的 b+0-3）照 postinstall 迁移后 → 改写的旧条目 → 第一级 → 新第二级试启动
#   legacy-trial-reset      同上，新第二级换成立即冷复位的假第二级：第 1–3 次加载它，第 4–6 次按指针文件（迁移时写的
#                           0.3.0）加载真实的 0.3.0（它的日志是 mode: action dispatch=on，来自保留的 options）；失败的版本
#                           一直留在记录里；第 4 次之后删掉登记文件（冒充新 HAL 的收尾）
#   legacy-trial-reset-scan 同上但没有指针文件：第 4–6 次目录扫描跳过失败的版本、加载 0.3.0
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
          action-normal action-tries failopen-oneshot bcb-present vab-merging bcb-dispatch migrate exec-missing
          rab-normal rab-recovery
          dual-preset dual-next dual-pending dual-setdef dual-sdmenu
          menu-windows menu-poweroff
          s1-cur s1-options s1-trial-ok s1-trial-repeat s1-trial-same s1-trial-return s1-trial-reset
          s1-trial-missing s1-trial-nowrite s1-norecord-pointer s1-norecord-scan s1-record-newer s1-none
          legacy-migrate legacy-trial-reset legacy-trial-reset-scan)
    [ -n "${FBI_IMG:-}" ] && [ -s "${FBI_IMG:-}" ] && [ -s "${FBI_MODULES:-/nonexistent}/order" ] && \
        SCEN+=(exec-bootloader exec-wipe exec-bootloop exec-tools)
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
for v in b-active b-try3 b-ok bcb-wipe bcb-wipe-migrated merging bcb-bootloader-migrated bootloop; do
    $FX misc --variant $v --out "$P/misc-$v.bin" || exit 1
done

if [ -n "${FBI_IMG:-}" ] && [ -s "${FBI_IMG:-}" ] && [ -s "${FBI_MODULES:-/nonexistent}/order" ]; then
    $FX exec-initrd --img "$FBI_IMG" --modules "$FBI_MODULES" --out "$P/exec.initrd" || exit 1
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

# ---------------------------------------------------------------- 一次运行
# run_one 名字 目录 [qemu_run 额外参数...] -- [check_boot 参数...]
run_one() {
    local name=$1 d=$2 rc=0
    shift 2
    local q=() c=()
    while [ $# -gt 0 ] && [ "$1" != -- ]; do q+=("$1"); shift; done
    [ $# -gt 0 ] && shift
    c=("$@")
    $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/before.json" || return 1
    $FX vars "$d/vars.fd" "$d/vars.fd.new" --oneshot gk3boot-e4.conf >/dev/null && mv "$d/vars.fd.new" "$d/vars.fd" || return 1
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
        --manifest "$d/manifest.json" --version "$BOOT_VERSION" "${c[@]}" || rc=1
    return $rc
}

# 动作模式的一次启动：act_run 场景 目录 序号。用全局数组 Q（qemu_run 额外参数）、C（check_boot 参数）、
# M（check_misc 参数）。盘和变量库接着上一次用（这才是"每次开机"）；gk3boot 是默认条目，不写 OneShot。
act_run() {
    local name=$1 d=$2 k=$3 rc=0 r out nl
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
        --manifest "$d/manifest.json" --version "$BOOT_VERSION" --mode action "${C[@]}" || rc=1
    echo "misc（BEFORE → AFTER）："
    python3 qemu/check_misc.py "$d/misc-before-$k.bin" "$d/misc-after-$k.bin" "${M[@]}" || rc=1
    return $rc
}

# 变量库里 systemd-boot 的 LoaderEntryOneShot 已经没了（用过即删，boot.c:1637-1640）、条目计数改名到了 $2
oneshot_gone() {   # $1 目录 $2 期望的条目文件名
    local v
    v=$($FX vars-get "$1/vars.fd" LoaderEntryOneShot)
    printf '  %s LoaderEntryOneShot = %s\n' "$([ "$v" = "(absent)" ] && echo ✓ || echo ✗)" "$v"
    python3 - "$1" "$2" "${3:-}" <<'PY' || return 1
import json, sys, glob
d, want = sys.argv[1], sys.argv[2]
k = sorted(glob.glob(d + "/after-*.json"))[-1]
names = [x for x in json.load(open(k))["esp"] if x.startswith("loader/entries/gk3boot-")]
good = names == ["loader/entries/" + want]
print("  %s 条目 = %s（期望 %s）" % ("✓" if good else "✗", names, want))
sys.exit(0 if good else 1)
PY
    [ "$v" = "(absent)" ]
}

# —— S15 双系统 ——
vset() {   # vset 目录 fixture.py vars 的参数…（--set NAME=VALUE / --del NAME / --oneshot X）
    local d=$1
    shift
    $FX vars "$d/vars.fd" "$d/vars.fd.new" "$@" >/dev/null && mv "$d/vars.fd.new" "$d/vars.fd"
}
vis() {    # vis 目录 变量名 期望值（"(absent)" = 不存在）
    local v
    v=$($FX vars-get "$1/vars.fd" "$2")
    if [ "$v" = "$3" ]; then echo "  ✓ $2 = $v"; else echo "  ✗ $2 = $v（期望 $3）"; return 1; fi
}
# 一次"冷开机去 Windows"：win_run 场景 目录 序号 —— 串口里出现假 Windows、没有 Linux；盘上除 misc 外不变；
# misc 交给 check_misc.py（全局数组 M）。入口这一路不写 ESP 日志（正常路径）。
win_run() {
    local name=$1 d=$2 k=$3 rc=0 out r
    say "$name #$k（期望进 Windows）"
    $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/before-$k.json" || return 1
    $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-before-$k.bin" || return 1
    python3 qemu/qemu_run.py --code "$CODE" --disk "$d/disk.img" --vars "$d/vars.fd" --log "$d/serial-$k.log" \
        --timeout 900 || rc=1
    $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/after-$k.json" || return 1
    $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-after-$k.bin" || return 1
    out=$($FX diff "$d/before-$k.json" "$d/after-$k.json" --allow-misc --new-logs-out "$d/newlogs-$k.txt"); r=$?
    printf '%s\n' "$out" | sed 's/^/  /'
    [ $r = 0 ] || rc=1
    t "没有新的 ESP 日志（去 Windows 是正常路径）" test ! -s "$d/newlogs-$k.txt" || rc=1
    t "串口：假 Windows 起来了（entry=${WIN_ID:-auto-windows}）" grep -q "GK3-FAKE-WINDOWS booted entry=\"${WIN_ID:-auto-windows}\"" "$d/serial-$k.log" || rc=1
    t "串口：没有 Linux / 假 Android 起来" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-ANDROID booted' '$d/serial-$k.log'" || rc=1
    t "串口：Windows 只起了一次（没有循环）" test "$(grep -c 'GK3-FAKE-WINDOWS booted' "$d/serial-$k.log")" = 1 || rc=1
    t "QEMU 是假 Windows 关的机（不是超时）" grep -q '^# qemu exit=0' "$d/serial-$k.log" || rc=1
    vis "$d" LoaderEntryOneShot "(absent)" || rc=1
    echo "misc（BEFORE → AFTER）："
    python3 qemu/check_misc.py "$d/misc-before-$k.bin" "$d/misc-after-$k.bin" "${M[@]}" || rc=1
    return $rc
}

fresh() {   # $1 目录，其余是 mkdisk 参数
    local d=$1
    shift
    rm -rf "$d" && mkdir -p "$d"
    $FX mkdisk --out "$d" "$@" >/dev/null || return 1
    cp "$VARS0" "$d/vars.fd"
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
S1OBS="gk3.observe=1 gk3.hold=1"
LEGACY_OPTS="gk3.observe=0 gk3.hint=a gk3.dispatch=1"
# s1opts 外层选项 版本目录 0|1 [s1why]：第一级交给第二级的 LoadOptions（gk3_s1_loadopts 的写法，这里独立拼一遍）
s1opts() {
    printf '%s%sgk3.s1=%s gk3.s1abi=1 gk3.ver=%s gk3.trial=%s%s' "$1" "${1:+ }" "$BOOT_VERSION" "$2" "$3" "${4:+ gk3.s1why=$4}"
}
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
    local name=$1 d=$2 k=$3 ver=$4 tr=$5 why=${6:-} slot=${7:-a} opts
    opts=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["gk3boot_options"])' "$d/manifest.json")
    s1_boot "$name" "$d" "$k" --version "$BOOT_VERSION" --kind linux --mode observe \
        --entry "$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["gk3boot_entry"])' "$d/manifest.json")" \
        --bootimg "$P/linux-$slot.img" --slot "$slot" --event "$([ "$slot" = a ] && echo none || echo forced)" \
        --load-options "$(s1opts "$opts" "$ver" "$tr" "$why")" \
        --dt-marker "gk3boot-dtb-$slot-$RUN" --initrd-marker "$IMARK"
}
no_fake() { t "串口：没有假第二级起来" sh -c "! grep -q 'GK3-FAKE-S2' '$1'"; }

OBS="gk3.observe=1 gk3.hold=1"
for s in "${SCEN[@]}"; do
    d=$O/$s
    case $s in
    real)
        say "real：真 gaokun3 boot.img（$(basename "${BOOTIMG:-?}")）→ 决策 / SHA1 / cmdline 与实机对拍 → 交给 zboot stub"
        fresh "$d" --bootimg "$BOOTIMG" --gk3boot-options "$OBS gk3.slot=a" && \
        run_one real "$d" --stop-on "handoff: StartImage" --stop-delay 45 --trace-int "$d/int.log" -- \
            --kind real --bootimg "$BOOTIMG" --slot a --event forced \
            --decision "boot slot=_a active=_a fallback=0" --proc-vector "$PROC_VEC" --int-log "$d/int.log" ;;
    linux-a)
        say "linux-a：通用 arm64 内核经 H2 起到 initramfs（DTB 表 / LoadFile2 / LoadOptions）"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --gk3boot-options "$OBS" && \
        run_one linux-a "$d" --machine-opts acpi=off -- \
            --kind linux --bootimg "$P/linux-a.img" --slot a --event none \
            --decision "boot slot=_a active=_a fallback=0" \
            --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" ;;
    linux-b)
        say "linux-b：misc 选 _b（会扣 tries，但观察模式不写）+ 长 cmdline + 旧 slot_suffix"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" \
            --gk3boot-options "$OBS" && \
        run_one linux-b "$d" --machine-opts acpi=off -- \
            --kind linux --bootimg "$P/linux-b.img" --slot b --event none \
            --decision "boot slot=_b active=_b fallback=0" --would-write "_b tries 6 -> 5" \
            --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK" ;;
    force-a)
        say "force-a：同 linux-b 的 misc，gk3.slot=a 强制 _a"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" \
            --gk3boot-options "$OBS gk3.slot=a" && \
        run_one force-a "$d" --machine-opts acpi=off -- \
            --kind linux --bootimg "$P/linux-a.img" --slot a --event forced \
            --decision "boot slot=_b active=_b fallback=0" --would-write "_b tries 6 -> 5" \
            --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" ;;
    strictnx)
        say "strictnx：linux-a 换 AAVMF strict-NX 固件"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --gk3boot-options "$OBS" && \
        run_one strictnx "$d" --machine-opts acpi=off --code "$CODE_NX" -- \
            --kind linux --bootimg "$P/linux-a.img" --slot a --event none \
            --decision "boot slot=_a active=_a fallback=0" \
            --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" ;;
    espfull)
        say "espfull：ESP 写满 —— 日志写不进去，照样启动"
        fresh "$d" --variant espfull --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --gk3boot-options "$OBS" && \
        run_one espfull "$d" --machine-opts acpi=off -- \
            --kind linux --espfull --bootimg "$P/linux-a.img" --slot a --event none \
            --decision "boot slot=_a active=_a fallback=0" \
            --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" ;;
    badsha)
        say "badsha：boot_a 的 SHA1(id) 对不上 → fail-open → 默认直连条目"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --corrupt-a --gk3boot-options "$OBS" && \
        run_one badsha "$d" -- --kind failopen --stage boot --decision "boot slot=_a active=_a fallback=0" ;;
    miscerr)
        say "miscerr：misc 读出 EIO（QEMU blkdebug）→ fail-open → 默认直连条目"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --gk3boot-options "$OBS" && {
            # misc 在 LBA 34–2047；gk3boot 读前 64 KiB（LBA 34–161）。注入点选 LBA 154：避开 GPT（0–33）、
            # 也避开 PartitionDxe 在 misc 这个子分区上探 MBR / GPT / El Torito / UDF 时读的几处（≤ LBA 106）
            printf '[inject-error]\nevent = "read_aio"\nerrno = "5"\nsector = "154"\n' > "$d/blkdebug.cfg"
            run_one miscerr "$d" --blkdebug "$d/blkdebug.cfg" -- --kind failopen --stage misc; } ;;
    action-normal)
        say "action-normal：动作模式、默认条目；_a 已成功 → 正常启动，misc 只多 GK3 记录，ESP 零写入"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --gk3boot-options "gk3.hold=1" \
            --gk3boot-entry gk3boot-android-a.conf && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --entry gk3boot-android-a.conf --streak 1
               --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 0 --rec-events 0)
            act_run "$s" "$d" 1; } ;;
    action-tries)
        say "action-tries：_b 15/3 未成功，Android 从不标成功 → 扣 3 次、第 4 次回落 _a、第 5 次不重复记"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-try3.bin" \
            --gk3boot-options "gk3.observe=0 gk3.hold=1" --gk3boot-entry gk3boot-android-b.conf \
            --loader-default '*-android-b.conf' && {
            r=0
            Q=(--machine-opts acpi=off)
            for k in 1 2 3; do
                C=(--kind linux --bootimg "$P/linux-b.img" --slot b --event none --entry gk3boot-android-b.conf --streak $k
                   --no-log --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK")
                M=(--bcab "a=14/1/ok b=15/$((3 - k))" --rec-streak $k --rec-flags 0 --rec-events 0)
                act_run "$s" "$d" $k || r=1
            done
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event fallback --entry gk3boot-android-b.conf --streak 4
               --decision "boot slot=_a active=_b fallback=1"
               --log-has '^note: fallback: active slot _b is not bootable .* -> booting _a; GK3 event fallback recorded$'
               --log-has '^misc: BCAB not written \(slot already successful\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 4 --rec-flags 0x2 --rec-events 1 --rec-event fallback:a:1)
            act_run "$s" "$d" 4 || r=1
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event fallback --entry gk3boot-android-b.conf --streak 5
               --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 5 --rec-flags 0x2 --rec-events 1 --rec-event fallback:a:1)
            act_run "$s" "$d" 5 || r=1
            [ $r = 0 ]; } ;;
    failopen-oneshot)
        say "failopen-oneshot：gk3boot 是默认条目（+3），boot_b 坏 → OneShot 指向直连条目 → 复位后进它，只进一次"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --corrupt-b --misc "$P/misc-b-ok.bin" \
            --gk3boot-options "gk3.hold=1" --gk3boot-entry 'gk3boot-android-b+3.conf' \
            --loader-default '*-android-b.conf' && {
            r=0
            mid=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["mid"])' "$d/manifest.json")
            Q=()
            for k in 1 2; do
                C=(--kind failopen --stage boot --oneshot "$mid-android-b.conf" --entry "gk3boot-android-b+$((3 - k))-$k.conf"
                   --decision "boot slot=_b active=_b fallback=0"
                   --log-has '^!! FAIL-OPEN at boot: boot_b: SHA1\(id\) MISMATCH'
                   --log-has "^mode: action dispatch=off force_slot=- hint=_b \(from entry name\) hold=1 s entry=gk3boot-android-b\+$((3 - k))-$k\.conf$")
                M=(--rec-streak $k --rec-flags 0 --rec-events 0)
                act_run "$s" "$d" $k || r=1
                echo "OneShot 用过即删、条目计数："
                oneshot_gone "$d" "gk3boot-android-b+$((3 - k))-$k.conf" || r=1
            done
            [ $r = 0 ]; } ;;
    bcb-present)
        say "bcb-present：BCB = boot-recovery --wipe_data，分派关 → 照常启动、BCB 原样，同一份 BCB 只记一次"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-bcb-wipe.bin" \
            --gk3boot-options "gk3.observe=0 gk3.hold=1" --gk3boot-entry gk3boot-android-a.conf && {
            r=0
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --entry gk3boot-android-a.conf --streak 1
               --log-has '^bcb: kind=wipe command="boot-recovery" args=3$'
               --log-has '^note: bcb: kind=wipe command="boot-recovery" present; dispatch is off \(E-K7\): NOT consumed, NOT cleared, booting Android'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 0 --rec-events 1 --rec-event bcb_ignored:-:3 --rec-bcb-seen)
            act_run "$s" "$d" 1 || r=1
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --entry gk3boot-android-a.conf --streak 2
               --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 2 --rec-flags 0 --rec-events 1 --rec-event bcb_ignored:-:3 --rec-bcb-seen)
            act_run "$s" "$d" 2 || r=1
            [ $r = 0 ]; } ;;
    vab-merging)
        say "vab-merging：VAB 合并中、_b 不可启动 → 守卫：不回落 _a，fail-open 到 _b 的直连条目"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-merging.bin" \
            --gk3boot-options "gk3.hold=1" --gk3boot-entry gk3boot-android-b.conf --loader-default '*-android-b.conf' && {
            mid=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["mid"])' "$d/manifest.json")
            Q=()
            C=(--kind failopen --stage decision --oneshot "$mid-android-b.conf" --entry gk3boot-android-b.conf
               --decision "merging slot=_b active=_b fallback=0"
               --log-has '^vab: valid merge_status=3 source=_a$'
               --log-has 'refusing to fall back to _a \(§4.3.2-4\)')
            M=(--unchanged)
            act_run "$s" "$d" 1; } ;;
    bcb-dispatch)
        say "bcb-dispatch：gk3.dispatch=1 + 已迁移记录 + wipe，但 ESP 上没有执行端 → 记日志、照常启动、BCB 原样（不消费）"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-bcb-wipe-migrated.bin" \
            --gk3boot-options "gk3.dispatch=1 gk3.hold=1" --gk3boot-entry gk3boot-android-a.conf && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --entry gk3boot-android-a.conf --streak 1
               --log-has '^mode: action dispatch=on '
               --log-has '^dispatch: action=executor why=wipe count=1$'
               --log-has '^note: executor \(why=wipe\) unavailable: .*fastboot\.img: not on the ESP .* -- booting Android instead \(BCB left as is\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            # 分派计数也不记（用进来之前那份记录）；"看到但没消费"的那份 BCB 照分派关时的规矩记一次 bcb_ignored
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event bcb_ignored:-:3 --rec-bcb-seen --rec-dispatch 0:0)
            act_run "$s" "$d" 1; } ;;
    exec-bootloader)
        say "exec-bootloader（S7c 端到端）：BCB=bootonce-bootloader → gk3boot 清 BCB、经 H2 引导同一个 boot_a 的内核 + fastboot.img"
        say "  → /init 起 gadget（dummy_udc）+ 真 gk3-fastbootd（TCP）→ 宿主 fastboot getvar all / reboot bootloader → 再进一次 → reboot → Android"
        need_exec && fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-bcb-bootloader-migrated.bin" \
            --gk3boot-options "gk3.dispatch=1 gk3.fbtcp=1 gk3.hold=1" --gk3boot-entry gk3boot-android-a.conf \
            --fastboot-img "$P/exec.initrd" && {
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
            t "#2 fastboot reboot → Android（fake init 跑起来，cmdline 带 androidboot.gk3boot.mode=action）" sh -c "
                grep -q 'GK3-INIT hello from the fixture initramfs' '$d/serial.txt' &&
                grep -q 'androidboot.slot_suffix=_a' '$d/serial.txt' && grep -q 'androidboot.gk3boot.mode=action' '$d/serial.txt'" || r=1
            t "QEMU 跑完（Android 关机）而不是超时" grep -q '^# qemu exit=0' "$d/serial.log" || r=1
            echo "misc（开机前 → 全部跑完）："
            python3 qemu/check_misc.py "$d/misc-before.bin" "$d/misc-after.bin" --bcb-cleared --rec-streak 1 \
                --rec-ok-streak 1 --rec-flags 1 --rec-events 0 --rec-dispatch 0:0 || r=1
            [ $r = 0 ]; } ;;
    exec-wipe)
        say "exec-wipe（S7c 端到端）：BCB=boot-recovery --wipe_data（已迁移）→ 执行端免确认擦 userdata / metadata → 回 Android"
        need_exec && fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-bcb-wipe-migrated.bin" \
            --gk3boot-options "gk3.dispatch=1 gk3.hold=1" --gk3boot-entry gk3boot-android-a.conf \
            --fastboot-img "$P/exec.initrd" && {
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
assert before[:4096] != bytes(4096), "夹具的 userdata 开头本来就是零？"
assert ud[:4096] == bytes(4096) and ud[:M] == bytes(M) and ud[-M:] == bytes(M), "userdata 没擦干净"
assert md == bytes(len(md)), "metadata 没清零"
EOF
            [ $? = 0 ] || r=1
            echo "misc（开机前 → 全部跑完）："
            # BCB 由执行端擦完才清；回 Android 那次分派计数作废（plan=none）
            python3 qemu/check_misc.py "$d/misc-before.bin" "$d/misc-after.bin" --bcb-cleared --rec-streak 1 \
                --rec-flags 1 --rec-events 0 --rec-dispatch 0:0 || r=1
            [ $r = 0 ]; } ;;
    exec-bootloop)
        say "exec-bootloop（S7c 端到端）：已确认的 _a 连续 5 次没开机完成 → 执行端菜单 why=bootloop → fastboot reboot → Android"
        need_exec && fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-bootloop.bin" \
            --gk3boot-options "gk3.dispatch=1 gk3.fbtcp=1 gk3.hold=1" --gk3boot-entry gk3boot-android-a.conf \
            --fastboot-img "$P/exec.initrd" && {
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
        say "exec-tools（S7c 端到端）：systemd-boot 菜单选 gk3boot-tools.conf（gk3.action=fastboot，经 OneShot）→ 执行端 → reboot → 默认条目"
        need_exec && fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --gk3boot-options "gk3.action=fastboot gk3.fbtcp=1 gk3.hold=1" --gk3boot-entry gk3boot-tools.conf \
            --fastboot-img "$P/exec.initrd" && {
            r=0
            host_script "$d" '
[ "$GK3_ON_N" = 1 ] && { fb getvar gk3-why > "$D/why.txt" 2>&1; fb reboot bootloader > "$D/rb-1.txt" 2>&1; }
[ "$GK3_ON_N" = 2 ] && { fb reboot > "$D/rb-2.txt" 2>&1; }'
            exec_run "$s" "$d" "" gk3boot-tools.conf || r=1
            t "gk3.action=fastboot → 执行端 why=fastboot（不看分派开关）" grep -q 'note: executor: why=fastboot (gk3.action) slot=_a' "$d/gk3boot.txt" || r=1
            t "getvar gk3-why = fastboot" grep -q 'gk3-why: fastboot' "$d/why.txt" || r=1
            t "分派关（没有 gk3.dispatch=1）：reboot bootloader 原地重起，不写 BCB（退出码 11）" sh -c "
                grep -q 'reboot requested: restart (exit code 11 for /init)' '$d/serial.txt' &&
                grep -q 'fastbootd: exited rc=11' '$d/serial.txt'" || r=1
            t "第二次 reboot → systemd-boot 默认条目（直连）" grep -q 'GK3-FAKE-ANDROID booted entry=' "$d/serial.txt" || r=1
            echo "misc（开机前 → 全部跑完）："
            python3 qemu/check_misc.py "$d/misc-before.bin" "$d/misc-after.bin" --rec-streak 0 --rec-flags 0 --rec-events 0 || r=1
            [ $r = 0 ]; } ;;
    exec-missing)
        say "exec-missing（S7c）：BCB=bootonce-bootloader（已迁移）但 ESP 上没有 fastboot.img → 照常启动 Android，BCB 不消费"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-bcb-bootloader-migrated.bin" \
            --gk3boot-options "gk3.dispatch=1 gk3.hold=1" --gk3boot-entry gk3boot-android-a.conf && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --entry gk3boot-android-a.conf --streak 1
               --log-has '^note: executor \(why=bootloader\) unavailable: .*not on the ESP .* -- booting Android instead \(BCB left as is\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event bcb_ignored:-:1 --rec-bcb-seen --rec-dispatch 0:0)
            act_run "$s" "$d" 1; } ;;
    rab-normal)
        say "rab-normal：boot_a是recovery-as-boot结构、BCB空 → 正常启动，cmdline带androidboot.force_normal_boot=1，ESP零写入"
        fresh "$d" --boot-a "$P/linux-a-rab.img" --boot-b "$P/linux-b.img" --gk3boot-options "gk3.hold=1" \
            --gk3boot-entry gk3boot-android-a.conf && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a-rab.img" --slot a --event none --entry gk3boot-android-a.conf --streak 1
               --force-normal-boot --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
            M=(--rec-streak 1 --rec-flags 0 --rec-events 0)
            act_run "$s" "$d" 1; } ;;
    rab-recovery)
        say "rab-recovery：wipe BCB + boot_a带recovery → 3次交给recovery（BCB留着）→ 第4次recovery_loop → 清掉之后正常启动"
        fresh "$d" --boot-a "$P/linux-a-rab.img" --boot-b "$P/linux-b.img" --misc "$P/misc-bcb-wipe-migrated.bin" \
            --gk3boot-options "gk3.dispatch=1 gk3.hold=1" --gk3boot-entry gk3boot-android-a.conf && {
            r=0
            Q=(--machine-opts acpi=off)
            for k in 1 2 3; do
                C=(--kind linux --bootimg "$P/linux-a-rab.img" --slot a --event recovery --entry gk3boot-android-a.conf
                   --log-has "^dispatch: action=recovery why=wipe count=$k\$"
                   --log-has '^ramdisk: boot_a gzip: first_stage_ramdisk/ yes, system/bin/recovery yes \[[0-9.]+ ms\]$'
                   --log-has "^note: recovery: BCB \"boot-recovery\" \(wipe\) -> boot_a's recovery, entry $k of 3; BCB left for the recovery; "
                   --log-has '^gk3boot: booting boot_a \(recovery\) via H2 '
                   --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
                # BCB、BCAB原样（check_misc的缺省），boot_streak不加，只有分派计数（why 3 = wipe）
                M=(--rec-streak 0 --rec-flags 1 --rec-events 0 --rec-dispatch 3:$k)
                act_run "$s" "$d" $k || r=1
            done
            C=(--kind linux --bootimg "$P/linux-a-rab.img" --slot a --event recovery_loop --entry gk3boot-android-a.conf
               --streak 1 --force-normal-boot
               --log-has '^dispatch: action=recovery_loop why=wipe count=4 clear_bcb_first$'
               --log-has '^note: recovery_loop: the same BCB "boot-recovery" \(wipe\) went to the recovery 3 times without being cleared and the executor is unavailable \(.*not on the ESP .*\): cleared it, event recovery_loop, booting Android$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
            # 执行端不可用：入口自己清BCB、记recovery_loop（slot a、aux 3 = wipe）、计数清零
            M=(--bcb-cleared --rec-streak 1 --rec-flags 1 --rec-events 1 --rec-event recovery_loop:a:3 --rec-dispatch 0:0)
            act_run "$s" "$d" 4 || r=1
            # 再写同一份BCB（同一个摘要）：计数已清零 ⇒ 从1数起，又交给recovery（HAL开机完成会清boot_streak）
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 --bcb-wipe >/dev/null || r=1
            C=(--kind linux --bootimg "$P/linux-a-rab.img" --slot a --event recovery --entry gk3boot-android-a.conf
               --log-has '^dispatch: action=recovery why=wipe count=1$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
            M=(--rec-streak 0 --rec-flags 1 --rec-dispatch 3:1)
            act_run "$s" "$d" 5 || r=1
            # 冒充recovery做完：清BCB
            $FX misc-set "$d/disk.img" "$d/manifest.json" --clear-bcb >/dev/null || r=1
            C=(--kind linux --bootimg "$P/linux-a-rab.img" --slot a --event none --entry gk3boot-android-a.conf --streak 1
               --force-normal-boot --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK_RAB")
            M=(--rec-streak 1 --rec-flags 1 --rec-dispatch 0:0)
            act_run "$s" "$d" 6 || r=1
            [ $r = 0 ]; } ;;
    migrate)
        say "migrate（S7c，§4.10）：分派开、记录没有迁移标记、BCB 里有一份存量 wipe → 只清不执行、置标记、照常启动"
        fresh "$d" --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-bcb-wipe.bin" \
            --gk3boot-options "gk3.dispatch=1 gk3.hold=1" --gk3boot-entry gk3boot-android-a.conf && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event bcb_dropped --entry gk3boot-android-a.conf --streak 1
               --log-has '^dispatch: action=migrate why=wipe count=0$'
               --log-has '^note: migration \(§4.10\): first run with dispatch on; existing BCB "boot-recovery" \(wipe\) cleared, NOT executed; marker set \(dispatch_ver 1\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--bcb-cleared --rec-streak 1 --rec-flags 1 --rec-events 2 --rec-event bcb_dropped:-:3 --rec-dispatch 0:0)
            act_run "$s" "$d" 1; } ;;
    dual-preset)
        say "dual-preset（S15）：Windows 为默认 —— Android 里的重启回 Android（预置 OneShot），从 Android 关机后冷开机进 Windows"
        fresh "$d" --windows --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --gk3boot-options "gk3.hold=1" \
            --gk3boot-entry gk3boot-android-a.conf && vset "$d" --set LoaderEntryDefault=auto-windows && {
            r=0
            Q=(--machine-opts acpi=off)
            # #1 默认是 Windows，用户在菜单里选 Android（= OneShot 指 gk3boot 条目）
            vset "$d" --oneshot gk3boot-android-a.conf || r=1
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --entry gk3boot-android-a.conf --streak 1
               --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-flags 0 --rec-events 0 --rec-default-os 2)
            act_run "$s" "$d" 1 || r=1
            vis "$d" LoaderEntryOneShot '*-android-a.conf' || r=1
            vis "$d" LoaderEntryDefault auto-windows || r=1
            # #2 Android 开机完成（HAL 清 streak）后重启：不动变量，预置的 OneShot 让它回到 Android
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 || r=1
            M=(--rec-streak 1 --rec-flags 0 --rec-events 0 --rec-default-os 2)
            act_run "$s" "$d" 2 || r=1
            t "#2 Android 里重启回到了 Android（不是默认的 Windows）" sh -c "! grep -q GK3-FAKE-WINDOWS '$d/serial-2.log'" || r=1
            vis "$d" LoaderEntryOneShot '*-android-a.conf' || r=1
            # #3 Android 开机完成后关机：on shutdown 的 mark-poweroff 置 clean_poweroff → 冷开机 → Windows
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 --poweroff || r=1
            M=(--rec-streak 0 --rec-flags 0 --rec-events 1 --rec-event to_windows:-:2 --rec-default-os 2)
            win_run "$s" "$d" 3 || r=1
            vis "$d" LoaderEntryDefault auto-windows || r=1
            # #4 再冷开机：没有 OneShot、没有标记 → systemd-boot 直接进 Windows，入口不跑、misc 一个字节不变
            M=(--unchanged)
            win_run "$s" "$d" 4 || r=1
            [ $r = 0 ]; } ;;
    dual-next)
        say "dual-next（S15）：默认 Android，GK3 里 next=windows（Parts 的'重启到 Windows'）→ Windows 一次 → 之后回 Android"
        fresh "$d" --windows --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --gk3boot-options "gk3.hold=1" \
            --gk3boot-entry gk3boot-android-a.conf && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 --next windows >/dev/null && {
            r=0
            M=(--rec-streak 0 --rec-next 0 --rec-flags 0 --rec-events 1 --rec-event to_windows:-:1 --rec-default-os 1)
            win_run "$s" "$d" 1 || r=1
            vis "$d" LoaderEntryDefault "(absent)" || r=1
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --entry gk3boot-android-a.conf --streak 1
               --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-next 0 --rec-flags 0 --rec-events 1 --rec-default-os 1)
            act_run "$s" "$d" 2 || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1     # 默认 Android：不预置
            [ $r = 0 ]; } ;;
    dual-pending)
        say "dual-pending（S15）：next=windows，但 _b 是 OTA 后还没确认的新槽（tries 计数中）→ 作废、照常启动 _b"
        fresh "$d" --windows --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --misc "$P/misc-b-active.bin" \
            --gk3boot-options "gk3.hold=1" --gk3boot-entry gk3boot-android-b.conf --loader-default '*-android-b.conf' && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 --next windows >/dev/null && {
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-b.img" --slot b --event none --entry gk3boot-android-b.conf --streak 1
               --no-log --dt-marker "gk3boot-dtb-b-$RUN" --initrd-marker "$IMARK")
            # intent_dropped：slot 字段 = 1（android_pending），aux = 1（next=windows）
            M=(--bcab "a=14/1/ok b=15/5" --rec-streak 1 --rec-next 0 --rec-flags 0 --rec-events 1
               --rec-event intent_dropped:1:1 --rec-default-os 1)
            act_run "$s" "$d" 1 && ! grep -q GK3-FAKE-WINDOWS "$d/serial-1.log"; } ;;
    dual-setdef)
        say "dual-setdef（S15）：不合法的 LoaderEntryDefault 被删、set_default=windows 改写成 gk3-windows.conf（U22）、再改回 Android"
        fresh "$d" --windows --gk3-windows-entry --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --gk3boot-options "gk3.hold=1" --gk3boot-entry gk3boot-android-a.conf && \
            vset "$d" --set LoaderEntryDefault=gk3boot-android-a.conf && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 --set-default windows >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --entry gk3boot-android-a.conf --streak 1
               --log-has '^dual: LoaderEntryDefault="gk3boot-android-a\.conf" \(NOT-LEGAL\) set_default=windows -> set Windows; default Windows$'
               --log-has '^dual: LoaderEntryDefault = gk3-windows\.conf \(read back OK\)$'
               --log-has '^note: dual: LoaderEntryDefault="gk3boot-android-a\.conf" is not a Windows entry id'
               --log-has '^dual: default is Windows: LoaderEntryOneShot=\*-android-a\.conf preset \(read back OK\)$'
               --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-set-default 0 --rec-flags 0 --rec-events 2 --rec-event default_set:0:2 --rec-default-os 2)
            act_run "$s" "$d" 1 || r=1
            vis "$d" LoaderEntryDefault gk3-windows.conf || r=1
            vis "$d" LoaderEntryOneShot '*-android-a.conf' || r=1
            # #2 Parts 改回 Android（HAL 写 set_default=android）后重启：经预置回入口 → 删变量、不再预置
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 --set-default android >/dev/null || r=1
            C=(--kind linux --bootimg "$P/linux-a.img" --slot a --event none --entry gk3boot-android-a.conf --streak 1
               --no-log --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK")
            M=(--rec-streak 1 --rec-set-default 0 --rec-flags 0 --rec-events 3 --rec-event default_set:0:1 --rec-default-os 1)
            act_run "$s" "$d" 2 || r=1
            vis "$d" LoaderEntryDefault "(absent)" || r=1
            vis "$d" LoaderEntryOneShot "(absent)" || r=1
            # #3 冷开机：没有任何变量 → loader.conf 的 default → 入口 → Android
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 >/dev/null || r=1
            M=(--rec-streak 1 --rec-flags 0 --rec-events 3 --rec-default-os 1)
            act_run "$s" "$d" 3 || r=1
            [ $r = 0 ]; } ;;
    dual-sdmenu)
        say "dual-sdmenu（S15，§4.4.4）：next=sdboot-menu → 入口清掉、返回 EFI_SUCCESS → systemd-boot 停在不倒计时的菜单上"
        fresh "$d" --windows --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --gk3boot-options "gk3.hold=1" \
            --gk3boot-entry gk3boot-android-a.conf && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 --next sdboot-menu --poweroff --default-os windows >/dev/null && {
            r=0
            $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-before-1.bin" || r=1
            $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/before-1.json" || r=1
            # 停在菜单上就不会自己结束：看到入口那一行后再等 20 秒（菜单的倒计时若还在，2 秒就会启动默认项）
            python3 qemu/qemu_run.py --code "$CODE" --disk "$d/disk.img" --vars "$d/vars.fd" --log "$d/serial-1.log" \
                --timeout 600 --stop-on "gk3boot: next=sdboot-menu -> back to the boot menu" --stop-delay 20 || r=1
            $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-after-1.bin" || r=1
            $FX snapshot "$d/disk.img" "$d/manifest.json" "$d/after-1.json" || r=1
            out=$($FX diff "$d/before-1.json" "$d/after-1.json" --allow-misc --new-logs-out "$d/newlogs-1.txt") || r=1
            printf '%s\n' "$out" | sed 's/^/  /'
            t "入口在屏幕上说了一句就回菜单" grep -q 'gk3boot: next=sdboot-menu -> back to the boot menu' "$d/serial-1.log" || r=1
            t "之后 20 秒里什么都没启动（菜单不倒计时，boot.c:2971-2976）" \
                sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-WINDOWS booted\|GK3-FAKE-ANDROID booted' '$d/serial-1.log'" || r=1
            t "入口只跑了一次（返回菜单后没有再被选中）" \
                test "$(grep -v '^# STOPPED' "$d/serial-1.log" | grep -c 'gk3boot: next=sdboot-menu')" = 1 || r=1
            t "返回之后 systemd-boot 重画了菜单、而且没有倒计时（不再出现 \"Boot in N s.\"）" python3 - "$d/serial-1.log" <<'EOF'
import sys
s = open(sys.argv[1], "rb").read().decode("utf-8", "replace")
after = s.split("gk3boot: next=sdboot-menu -> back to the boot menu")[1].split("# STOPPED")[0]
assert "gk3boot (default entry)" in after, "菜单没重画"
assert "Boot in" not in after, "还在倒计时"
EOF
            t "没有新的 ESP 日志" test ! -s "$d/newlogs-1.txt" || r=1
            echo "misc（BEFORE → AFTER）："
            # next 清掉；clean_poweroff 作废（intent_dropped：slot 1 = android_pending、aux 2 = clean_poweroff）；streak 不加
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 0 --rec-next 0 \
                --rec-flags 0 --rec-events 1 --rec-event intent_dropped:1:2 --rec-default-os 1 || r=1
            [ $r = 0 ]; } ;;
    menu-windows)
        say "menu-windows：启动菜单选 Windows → 入口直接链式加载 bootmgfw（LoaderEntrySelected 仍是入口条目）"
        fresh "$d" --windows --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --gk3boot-options "gk3.hold=1 gk3.menupick=windows" --gk3boot-entry gk3boot-android-a.conf && {
            M=(--unchanged)
            WIN_ID=gk3boot-android-a.conf win_run "$s" "$d" 1; } ;;
    menu-poweroff)
        say "menu-poweroff：启动菜单选关机 → 什么都不启动"
        fresh "$d" --windows --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --gk3boot-options "gk3.hold=1 gk3.menupick=poweroff" --gk3boot-entry gk3boot-android-a.conf && {
            r=0
            $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-before-1.bin" || r=1
            python3 qemu/qemu_run.py --code "$CODE" --disk "$d/disk.img" --vars "$d/vars.fd" --log "$d/serial-1.log" \
                --timeout 600 || r=1
            $FX misc-get "$d/disk.img" "$d/manifest.json" "$d/misc-after-1.bin" || r=1
            t "什么都没启动" sh -c "! grep -q 'GK3-INIT hello\|GK3-FAKE-WINDOWS booted\|GK3-FAKE-ANDROID booted' '$d/serial-1.log'" || r=1
            t "QEMU 是入口关的机（不是超时）" grep -q '^# qemu exit=0' "$d/serial-1.log" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
            [ $r = 0 ]; } ;;
    s1-cur)
        say "s1-cur：记录有当前版本 0.4.0 → 第一级加载它（指针文件指着 0.3.9 也不用）→ 动作模式启动 Android；版本块不变"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.4.0=real --s2-dir 0.3.9=print --current 0.3.9 && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur 0.4.0 >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --entry gk3-android.conf --streak 1 \
                --no-log --bootimg "$P/linux-a.img" --slot a --event none \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 1 --rec-flags 0 \
                --rec-events 0 --s2-unchanged --s2 cur=0.4.0 --s2 state=none || r=1
            [ $r = 0 ]; } ;;
    s1-options)
        say "s1-options：测试条目带 gk3.slot=b 与伪造的 gk3.trial=1 → gk3.slot=b 原样转交，伪造的键被去掉"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" --s2-dir 0.4.0=real \
            --s1-options "gk3.slot=b gk3.trial=1 $S1OBS" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --s2-cur 0.4.0 >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode observe --entry gk3-s1test.conf \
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
    s1-norecord-pointer)
        say "s1-norecord-pointer：记录全零 → 按指针文件加载 0.4.0（gk3.s1why=no_cur,pointer），版本更高的 0.5.0 不经扫描加载"
        fresh "$d" --layout s1 --boot-a "$P/linux-a.img" --boot-b "$P/linux-b.img" \
            --s2-dir 0.4.0=real --s2-dir 0.5.0=print --current 0.4.0 --s1-options "$S1OBS" && \
            $FX misc-set "$d/disk.img" "$d/manifest.json" --zero-rec >/dev/null && {
            r=0
            Q=(--machine-opts acpi=off)
            s1_run "$s" "$d" 1 || r=1
            no_fake "$d/serial-1.txt" || r=1
            s1_obs "$s" "$d" 1 0.4.0 0 no_cur,pointer || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --unchanged || r=1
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
            s1_boot "$s" "$d" 1 --version "$BOOT_VERSION" --kind linux --mode action --entry gk3boot-android-a.conf \
                --streak 1 --bootimg "$P/linux-a.img" --slot a --event none \
                --load-options "$(s1opts "$LEGACY_OPTS" 0.4.1 1)" \
                --log-has '^mode: action dispatch=on ' --log-has '^dispatch: action=migrate ' \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 1 --rec-flags 1 \
                --rec-events 1 --rec-event migrated:-:1 --s2 state=pending --s2 left=2 --s2 slot=a \
                --s2 trial=0.4.1 --s2 cur= --s2 req=00000000000000a1 || r=1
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
            s1_boot "$s" "$d" 1 --version 0.3.0 --kind linux --mode action --entry gk3boot-android-a.conf --streak 1 \
                --bootimg "$P/linux-a.img" --slot a --event none \
                --load-options "$(s1opts "$LEGACY_OPTS" 0.3.0 0 "trial_exhausted,no_cur,$why")" \
                --log-has '^mode: action dispatch=on ' --log-has '^dispatch: action=migrate ' \
                --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
            python3 qemu/check_misc.py "$d/misc-before-1.bin" "$d/misc-after-1.bin" --rec-streak 1 --rec-flags 1 \
                --rec-events 2 --rec-event migrated:-:1 --s2 state=failed --s2 left=0 --s2 trial=0.4.1 --s2 cur= \
                --s2 req=00000000000000a1 || r=1
            # 新 HAL 的收尾（via_s1 为假：不提交、不回收 0.4.1）：删登记文件；开机完成清 boot_streak
            $FX esp-rm "$d/disk.img" "$d/manifest.json" EFI/gk3boot/trial >/dev/null || r=1
            for k in 2 3; do
                $FX misc-set "$d/disk.img" "$d/manifest.json" --streak 0 >/dev/null || r=1
                s1_run "$s" "$d" $k || r=1
                no_fake "$d/serial-$k.txt" || r=1
                s1_boot "$s" "$d" $k --version 0.3.0 --kind linux --mode action --entry gk3boot-android-a.conf \
                    --streak 1 --no-log --bootimg "$P/linux-a.img" --slot a --event none \
                    --dt-marker "gk3boot-dtb-a-$RUN" --initrd-marker "$IMARK" || r=1
                t "#$k 0.3.0 收到的选项：no_cur,$why（0.3.0 正常路径不写日志，从串口里看不到；这里只看第一级没有再试 0.4.1）" \
                    sh -c "! grep -q 'gk3.ver=0.4.1' '$d/serial-$k.txt'" || r=1
                python3 qemu/check_misc.py "$d/misc-before-$k.bin" "$d/misc-after-$k.bin" --rec-streak 1 --rec-flags 1 \
                    --s2-unchanged --s2 state=failed --s2 trial=0.4.1 || r=1
            done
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
