#!/usr/bin/env bash
# 构建随ROM打包的启动程序（device/huawei/gaokun3/prebuilt-gk3boot/的gk3boot.efi、gk3boot-stage1.efi、fastboot.img
# 与version）：
#
#   bash scripts/build-prebuilt.sh <输出目录>
#
# 1. 主机单测（make test），不通过就不构建；
# 2. gk3boot.efi（第二级）与gk3boot-stage1.efi（第一级，装到ESP上的\EFI\gk3boot\gk3boot.efi）：在gk3boot-build镜像里
#    编（与test-boot.sh同一个镜像），两者的版本串相同；
# 3. fastboot.img：scripts/build-fastboot-img.sh（fbi-build镜像）。
#
# 版本串由scripts/version.sh给出：发布tag vX.Y.Z上为X.Y.Z，其后的提交为git describe的形式。工作树有未提交的
# 改动时拒绝构建（开发中的版本用test-boot.sh编，版本串带.dirty）。随ROM发布的产物由CI在tag上构建（README §8.4）。
#
# 两份构建镜像固定了基础镜像与编译器、binutils等包的版本，产物只随源码变化。
#
# 镜像是arm64的。x86_64宿主上用DOCKER_DEFAULT_PLATFORM=linux/arm64跑，宿主须已注册qemu-user的binfmt
# （Debian/Ubuntu：apt install qemu-user-static）。
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:?用法：build-prebuilt.sh <输出目录>}
IMG=${GK3_DOCKER_PREFIX:-}gk3boot-build
die() { echo "✗ $*" >&2; exit 1; }
# build-fastboot-img.sh的开发用开关：换成别的守护进程或不带守护进程会让产物与版本串对不上
unset GK3_FASTBOOTD

[ -z "$(git -C "$ROOT" status --porcelain)" ] || die "工作树有未提交的改动"
REV=$(git -C "$ROOT" rev-parse HEAD)
V=$(bash "$ROOT/scripts/version.sh")
export GK3_SRC_REV=$REV GK3_FBD_VER=$V
# 构建期间容器经挂载读工作树：结束后再核对一次，期间有改动就作废
recheck() {
    [ -z "$(git -C "$ROOT" status --porcelain)" ] && [ "$(git -C "$ROOT" rev-parse HEAD)" = "$REV" ] ||
        die "构建期间工作树有变动，产物作废"
}
echo "▶ 版本串 $V（$(git -C "$ROOT" log -1 --format='%h %cs %s' "$REV")）"

if [ "$(uname -m)" != aarch64 ] && [ "$(uname -m)" != arm64 ]; then
    export DOCKER_DEFAULT_PLATFORM=${DOCKER_DEFAULT_PLATFORM:-linux/arm64}
    # Linux宿主上docker直接用宿主内核的binfmt；macOS等由docker所在的虚拟机负责，这里不查
    if [ "$(uname -s)" = Linux ] && [ ! -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ]; then
        die "宿主未注册qemu-aarch64的binfmt，无法运行arm64镜像（Debian/Ubuntu：apt install qemu-user-static）"
    fi
fi
docker info >/dev/null 2>&1 || die "docker不通"

echo "▶ 主机单测"
TLOG=$ROOT/build/prebuilt-test.log
mkdir -p "$ROOT/build"
make -s -C "$ROOT" test > "$TLOG" 2>&1 || { tail -n 20 "$TLOG"; die "主机单测未通过"; }
tail -n 1 "$TLOG"

echo "▶ 构建环境镜像 ${IMG}（scripts/gk3boot-build.Dockerfile）"
docker build -q -t "$IMG" ${GK3_DEBIAN_MIRROR:+--build-arg GK3_DEBIAN_MIRROR=$GK3_DEBIAN_MIRROR} \
    -f "$ROOT/scripts/gk3boot-build.Dockerfile" "$ROOT/scripts" >/dev/null \
    || die "镜像构建失败（网络？试GK3_DEBIAN_MIRROR=…）"
arch=$(docker run --rm "$IMG" uname -m) || die "无法运行构建镜像（x86_64宿主要先注册qemu-user的binfmt）"
[ "$arch" = aarch64 ] || die "构建镜像是$arch，不是aarch64（x86_64宿主要先注册qemu-user的binfmt）"

echo "▶ gk3boot.efi、gk3boot-stage1.efi"
# 在容器里清：rootful docker留下的目录属于root，宿主上的普通用户删不掉。efi/Makefile的all含check：断言第一级的
# 大小上限与标记
docker run --rm -v "$ROOT:/src" -w /src "$IMG" sh -c 'rm -rf build/efi && make -s -C efi BOOT_VERSION="$1"' \
    _ "$V" || die "gk3boot.efi / gk3boot-stage1.efi构建失败"

echo "▶ fastboot.img"
bash "$ROOT/scripts/build-fastboot-img.sh" || die "fastboot.img构建失败"

recheck
mkdir -p "$OUT"
cp "$ROOT/build/efi/gk3boot.efi" "$OUT/gk3boot.efi"
cp "$ROOT/build/efi/gk3boot-stage1.efi" "$OUT/gk3boot-stage1.efi"
cp "$ROOT/build/fastboot/fastboot.img" "$OUT/fastboot.img"
echo "$V" > "$OUT/version"
e=$(LC_ALL=C grep -ao "gk3boot-[A-Za-z0-9._+-]*" "$OUT/gk3boot.efi" | sort -u | tr '\n' ' ' || true)
[ "$e" = "gk3boot-$V " ] || die "gk3boot.efi里的版本串是'$e'，应为gk3boot-$V"
# 第一级的标记"gk3boot-stage1 <版本>"（postinstall据此确认它是第一级、是哪一版）
LC_ALL=C grep -qaF "gk3boot-stage1 $V" "$OUT/gk3boot-stage1.efi" || die "gk3boot-stage1.efi里没有标记'gk3boot-stage1 $V'"
echo "▶ $OUT"
( cd "$OUT" && sha256sum gk3boot.efi gk3boot-stage1.efi fastboot.img && cat version )
