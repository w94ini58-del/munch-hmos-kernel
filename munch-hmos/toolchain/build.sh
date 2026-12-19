#!/bin/bash
# 一条命令出可上机的 boot.img
#   ./build.sh v35 init-v13.c            # 用默认 ohos8.erofs
#   ./build.sh v35 init-v13.c /path/x.erofs
# 所有中间产物都落在持久卷 /home/user/harmony-munch/build/<版本>/，
# 不再写 /tmp（云主机 /tmp 会被清），工具链与内核头由 toolchain/setup-env.sh 自愈。
set -e
B=/home/user/harmony-munch
VER=${1:?用法: ./build.sh <版本号> <init源文件> [erofs]}
INIT_SRC=${2:?需要 init 源文件名，例如 init-v12.c}
EROFS=${3:-$B/ohos-min/ohos8.erofs}
SRC=$(cd "$(dirname "$0")" && pwd)
WORK=$B/build/$VER
mkdir -p "$WORK"

# shellcheck source=/dev/null
source $B/toolchain/setup-env.sh

echo "[build] 编译 init（$INIT_SRC）..."
aarch64-linux-gnu-gcc -static -O2 -idirafter "$MUNCH_HDR" -o "$WORK/init" \
  "$SRC/boot/$INIT_SRC" "$SRC/boot/drm-paint9.c" "$SRC/boot/touch-read.c" \
  "$SRC/boot/binder-test.c" "$SRC/boot/erofs-test.c" "$SRC/boot/ohos-boot.c" \
  2>"$WORK/cc.log" || { echo "[build] 编译失败："; grep -E "error" "$WORK/cc.log" | head -10; exit 1; }
echo "[build] init $(stat -c%s "$WORK/init") 字节"

echo "[build] 组 ramdisk（init + test.erofs + ohos.erofs）..."
RD=$WORK/rd
rm -rf "$RD"; mkdir -p "$RD"
cp "$WORK/init" "$RD/init"; chmod 755 "$RD/init"
cp "$B/ohos-min/test.erofs" "$RD/test.erofs"
cp "$EROFS" "$RD/ohos.erofs"
(cd "$RD" && find . -depth -print | cpio -o -H newc 2>/dev/null | gzip -9 > "$WORK/ramdisk.cpio.gz")
echo "[build] ramdisk $(stat -c%s "$WORK/ramdisk.cpio.gz") 字节"

echo "[build] 打 boot.img..."
python3 "$SRC/tools/pack-boot.py" \
  "$B/firmware/munch_images_OS1.0.4.0.ULMCNXM_14.0/images/boot.img" \
  "$B/out_image/v22-Image" "$B/out_image/boot-$VER.img" \
  --ramdisk "$WORK/ramdisk.cpio.gz" \
  --cmdline "console=tty0 console=ttyGS0,115200n8 loglevel=8 ignore_loglevel panic=300 munch_hdr=1 ohos.boot.hardware=munch ohos.boot.slot=_a default_boot_device=/dev/block/by-name/super" \
  | tail -4

echo "[build] 独立核查..."
python3 "$B/ohos-min/check-boot.py" "$B/out_image/boot-$VER.img" | tail -6
echo "[build] 产物: $B/out_image/boot-$VER.img"
sha256sum "$B/out_image/boot-$VER.img"
