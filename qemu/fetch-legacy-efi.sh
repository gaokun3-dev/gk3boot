#!/usr/bin/env bash
# 取 gk3boot v0.3.0 发布版的 gk3boot.efi（qemu/run-boot-tests.sh 的 legacy-* 场景用：从 0.3.0 布局迁移时，回落到的
# 是真实的 0.3.0 —— 它不传 androidboot.gk3boot.s1、分派开关缺省为 0，不能拿当前构建冒充）。
#
#   bash qemu/fetch-legacy-efi.sh <缓存目录>
#
# 在宿主上跑（scripts/test-boot.sh 调用；构建镜像里没有 CA 证书，下不了 https）。版本与 sha256 同 gaokun3 设备树
# prebuilt-gk3boot/gk3boot.lock 的 version、commit 与 gk3boot.efi 三项（version=0.3.0，commit da4dc2d）。缓存在且 sha256 对就不再联网。
# 离线时：GK3_LEGACY_EFI=/path/gk3boot.efi bash scripts/test-boot.sh（同样校验 sha256）。
set -euo pipefail
C=$1
V=0.3.0
SHA=279b2a5484c89b2b12e9bba2686bf72b2bb37530cf6e66e01c9da41a65791341
URL=https://github.com/gaokun3-dev/gk3boot/releases/download/v$V/gk3boot.efi
sha() { if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }
mkdir -p "$C"
if [ -s "$C/gk3boot.efi" ] && [ "$(sha "$C/gk3boot.efi")" = "$SHA" ]; then
    echo "  旧版第二级（缓存）：gk3boot $V sha256=${SHA:0:16}…"
    exit 0
fi
curl -fsSL -o "$C/gk3boot.efi.new" "$URL"
got=$(sha "$C/gk3boot.efi.new")
[ "$got" = "$SHA" ] || { echo "✗ $URL 的 sha256 是 $got，应为 $SHA" >&2; rm -f "$C/gk3boot.efi.new"; exit 1; }
mv "$C/gk3boot.efi.new" "$C/gk3boot.efi"
echo "  旧版第二级（新取）：gk3boot $V sha256=${SHA:0:16}…"
