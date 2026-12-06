#!/bin/bash
# Galaxy Tab S7+ (SM-T970): turn Mu-Silicium's Mu-gts7xl.img into the image
# that the Samsung bootloader (ABL, unlocked) starts from the BOOT partition.
#
#   uefi/make-boot-image.sh <Mu-Silicium dir> <stock boot.img> <AVB key> [out dir]
#
# The ABL only starts a header v2 image with page size 4096 whose DTB section
# is the one of the stock boot.img (it must match the stock DTBO partition,
# which stays untouched); Mu-Silicium builds header v1 with appended DTBs.
# So: the gzip'd UEFI (shim + FD) is unpacked, packed again as header v2 with
# the stock DTB section, and signed for Samsung's ABL with
# tools/sign-samsung-bootimg.py and AOSP's public AVB test key
# (external/avb/test/data/testkey_rsa4096.pem).
#
# stock boot.img: from the AP_ tar of the installed firmware release:
#   tar -xOf AP_*.tar.md5 boot.img.lz4 | lz4 -dc > boot.img
# Output: mu-gts7xl-boot-v2.img (BOOT), vbmeta-disabled.img (VBMETA).
# Needs python3 and avbtool (android-tools, or AOSP's avbtool.py on PATH).
set -euo pipefail

MU=${1:?usage: $0 <Mu-Silicium dir> <stock boot.img> <AVB key> [out dir]}
STOCK=${2:?usage: $0 <Mu-Silicium dir> <stock boot.img> <AVB key> [out dir]}
KEY=${3:?usage: $0 <Mu-Silicium dir> <stock boot.img> <AVB key> [out dir]}
OUT=${4:-$PWD}
HERE=$(cd "$(dirname "$0")" && pwd)
SIGN=$HERE/../tools/sign-samsung-bootimg.py
[ -f "$SIGN" ] || SIGN=$HERE/../sign-samsung-bootimg.py	# working tree layout

die() { echo "$*" >&2; exit 1; }
for t in python3 avbtool; do command -v "$t" >/dev/null || die "missing: $t"; done
[ -f "$MU/Mu-gts7xl.img" ] || die "no $MU/Mu-gts7xl.img (build_uefi.py -d gts7xl first)"
[ -f "$MU/Resources/Scripts/mkbootimg.py" ] || die "no $MU/Resources/Scripts/mkbootimg.py"
[ -f "$STOCK" ] || die "no $STOCK"
[ -f "$KEY" ] || die "no $KEY"
mkdir -p "$OUT"
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT

# Mu image (header v1): kernel = gzip(shim + FD) + appended DTBs -> shim + FD;
# stock image (header v2): its DTB section, as it is.
python3 "$HERE/bootimg-parts.py" uefi "$MU/Mu-gts7xl.img" "$W/mu-fd.bin"
python3 "$HERE/bootimg-parts.py" dtb "$STOCK" "$W/stock.dtb"

python3 "$MU/Resources/Scripts/mkbootimg.py" --header_version 2 --pagesize 4096 \
    --base 0 --kernel_offset 0x8000 --ramdisk_offset 0x02000000 \
    --tags_offset 0x01e00000 --dtb_offset 0x01f00000 \
    --kernel "$W/mu-fd.bin" --ramdisk "$MU/Resources/ramdisk" --dtb "$W/stock.dtb" \
    -o "$W/Mu-gts7xl-v2.img"
python3 "$SIGN" "$W/Mu-gts7xl-v2.img" "$OUT/mu-gts7xl-boot-v2.img" boot --key "$KEY"

# vbmeta with verification disabled (flag 2), for the VBMETA partition
avbtool make_vbmeta_image --flags 2 --padding_size 4096 --output "$OUT/vbmeta-disabled.img"
echo "BOOT: $OUT/mu-gts7xl-boot-v2.img  VBMETA: $OUT/vbmeta-disabled.img"
