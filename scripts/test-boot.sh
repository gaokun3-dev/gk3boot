#!/usr/bin/env bash
# 第一级与第二级一键：构建 → 准备测试载荷 → 造测试盘 → QEMU aarch64 + AAVMF + systemd-boot 257.13
# → 收串口 → 判 PASS/FAIL。说明见 README.md §8.2。
#
#   bash scripts/test-boot.sh                       全部场景（列表见 qemu/run-boot-tests.sh 的开头；没有 GK3_BOOTIMG 时跳过 real）
#   bash scripts/test-boot.sh linux-a badsha        只跑列出的场景
#   GK3_BOOTIMG=/path/boot.img bash scripts/test-boot.sh real
#       real 场景用的真 boot.img（不给就跳过 real）
#   GK3_TEST_KERNEL=/path/vmlinuz bash scripts/test-boot.sh
#       换一个通用 arm64 EFI-stub 内核（默认第一次从 Debian 取 linux-image-*-arm64-unsigned，缓存在 build/cache/）
#   GK3_DEBIAN_MIRROR=http://mirrors.ustc.edu.cn/debian bash scripts/test-boot.sh   换源
#   GK3_LEGACY_EFI=/path/gk3boot.efi bash scripts/test-boot.sh
#       legacy-* 场景用的 v0.3.0 发布版 gk3boot.efi（不给就由 qemu/fetch-legacy-efi.sh 从 release 取，缓存在 build/cache/legacy/）
#   GK3_VISOR_EFI=/path/visor_aa64.efi bash scripts/test-boot.sh
#       外层换成 Visor 的 visor-* 场景（Visor fork 的 release 资产 visor_aa64.efi；不给就不跑这几个场景）
#
# 要 docker（本机是 colima：`colima start`；用完 `colima stop`）。全程离线于设备：不碰 adb、不碰构建机。
# 产物：build/efi/gk3boot.efi（上机用的就是这一份）；串口与日志在 build/qemu-boot/。
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
IMG=${GK3_DOCKER_PREFIX:-}gk3boot-build   # GK3_DOCKER_PREFIX：与别的会话共用 colima 时加前缀

docker info >/dev/null 2>&1 || { echo "✗ docker 不通 —— 本机先 colima start" >&2; exit 2; }

echo "▶ 构建环境镜像 ${IMG}（scripts/gk3boot-build.Dockerfile）"
docker build -q -t "$IMG" ${GK3_DEBIAN_MIRROR:+--build-arg GK3_DEBIAN_MIRROR=$GK3_DEBIAN_MIRROR} \
    -f "$ROOT/scripts/gk3boot-build.Dockerfile" "$ROOT/scripts" >/dev/null \
    || { echo "✗ 镜像构建失败（网络？试 GK3_DEBIAN_MIRROR=…）" >&2; exit 1; }

# 真 boot.img：由GK3_BOOTIMG指定（如设备上导出的boot_a）
BOOTIMG=${GK3_BOOTIMG:-}
MNT=()
if [ -n "$BOOTIMG" ]; then
    [ -f "$BOOTIMG" ] || { echo "✗ $BOOTIMG 不存在" >&2; exit 2; }
    MNT+=(-v "$BOOTIMG:/bootimg/boot.img:ro" -e BOOTIMG=/bootimg/boot.img)
    echo "▶ real 场景用 $BOOTIMG"
else
    echo "▶ 没找到真 boot.img，跳过 real 场景"
fi
# 旧版第二级（v0.3.0 发布版，legacy-* 场景）：构建镜像里没有 CA 证书，在宿主上取；取不到时 legacy-* 场景失败
if [ -n "${GK3_LEGACY_EFI:-}" ]; then
    [ -f "$GK3_LEGACY_EFI" ] || { echo "✗ $GK3_LEGACY_EFI 不存在" >&2; exit 2; }
    MNT+=(-v "$GK3_LEGACY_EFI:/legacy/gk3boot.efi:ro" -e GK3_LEGACY_EFI=/legacy/gk3boot.efi)
else
    bash "$ROOT/qemu/fetch-legacy-efi.sh" "$ROOT/build/cache/legacy" || echo "⚠️ 取不到 v0.3.0 的 gk3boot.efi（legacy-* 场景会失败；离线时给 GK3_LEGACY_EFI=…）"
fi
# 外层 Visor（visor-* 场景）：给了才跑
if [ -n "${GK3_VISOR_EFI:-}" ]; then
    [ -f "$GK3_VISOR_EFI" ] || { echo "✗ $GK3_VISOR_EFI 不存在" >&2; exit 2; }
    MNT+=(-v "$GK3_VISOR_EFI:/visor/visor_aa64.efi:ro" -e VISOR_EFI=/visor/visor_aa64.efi)
    echo "▶ visor-* 场景用 $GK3_VISOR_EFI"
fi
if [ -n "${GK3_TEST_KERNEL:-}" ]; then
    [ -f "$GK3_TEST_KERNEL" ] || { echo "✗ $GK3_TEST_KERNEL 不存在" >&2; exit 2; }
    MNT+=(-v "$GK3_TEST_KERNEL:/testkernel/vmlinuz:ro" -e GK3_TEST_KERNEL=/testkernel/vmlinuz)
fi
# S7c 执行端端到端（exec-* 场景）：fastboot.img（build-fastboot-img.sh）与 build/cache-fbi/（initramfs/test/run-tests.sh
# --prep）都在时自动加上；测试内核换成 cache-fbi 那一份 —— overlay 里的模块必须与内核同版本。
FB=$ROOT/build
if [ -s "$FB/fastboot/fastboot.img" ] && [ -s "$FB/cache-fbi/vmlinuz" ] && [ -s "$FB/cache-fbi/modules/order" ]; then
    MNT+=(-e FBI_IMG=/src/build/fastboot/fastboot.img -e FBI_MODULES=/src/build/cache-fbi/modules)
    if [ -z "${GK3_TEST_KERNEL:-}" ]; then
        MNT+=(-e GK3_TEST_KERNEL=/src/build/cache-fbi/vmlinuz)
    else
        echo "⚠️ 给了 GK3_TEST_KERNEL：exec-* 场景的模块来自 build/cache-fbi，版本对不上就会 insmod 失败"
    fi
    echo "▶ 执行端端到端：fastboot.img $(shasum -a 256 "$FB/fastboot/fastboot.img" | cut -c1-16)…，内核 $(cat "$FB/cache-fbi/vmlinuz.version")"
else
    echo "▶ 没有 build/fastboot/fastboot.img 或 build/cache-fbi/（exec-* 场景跳过；scripts/test-executor.sh 会先备齐）"
fi

# 版本串进 androidboot.bootloader=gk3boot-<串>（→ ro.bootloader）：只准 [A-Za-z0-9._+-]
BOOT_VERSION=$(bash "$ROOT/scripts/version.sh" 2>/dev/null || echo unknown)
echo "▶ gk3boot 版本串 $BOOT_VERSION"

docker run --rm -v "$ROOT:/src" "${MNT[@]}" -e BOOT_VERSION="$BOOT_VERSION" \
    ${GK3_DEBIAN_MIRROR:+-e GK3_DEBIAN_MIRROR=$GK3_DEBIAN_MIRROR} -w /src "$IMG" \
    bash qemu/run-boot-tests.sh "$@"
rc=$?
f=$ROOT/build/efi/gk3boot.efi
[ -f "$f" ] && echo "   宿主路径：$f  sha256 $(shasum -a 256 "$f" | cut -d' ' -f1)"
exit $rc
