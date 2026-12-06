#!/bin/bash
# Galaxy Tab S7+ (SM-T970): build the EFI system partition image for the
# "cache" partition, as an Android sparse image for heimdall --CACHE.
#
#   tools/make-esp.sh <Image> <DTB> [out.sparse.img]      [./esp.sparse.img]
#
# Mu-Silicium (in BOOT) starts EFI/BOOT/BOOTAA64.EFI = the kernel Image (EFI
# stub, uncompressed); the kernel's built-in command line loads the device
# tree from EFI/BOOT/GTS7XL.DTB (dtb=). The empty flag file EFI/BOOT/ROOT makes
# the built-in initramfs boot the Arch root on userdata; without it, it stays
# in its diagnostics mode (USB network, telnet on 172.16.42.1).
#
# The FAT32 has 4096-byte sectors like the UFS blocks under it, and download
# mode only takes a sparse image (it refuses a raw FAT image).
# Needs: mkfs.vfat (dosfstools), mtools >= 4.0.49 (4 KiB sectors), img2simg.
set -euo pipefail

IMAGE=${1:?usage: $0 <Image> <DTB> [out.sparse.img]}
DTB=${2:?usage: $0 <Image> <DTB> [out.sparse.img]}
OUT=${3:-$PWD/esp.sparse.img}
SIZE=419430400		# the cache partition: 400 MiB

die() { echo "$*" >&2; exit 1; }
for t in mkfs.vfat mmd mcopy mdir img2simg; do command -v "$t" >/dev/null || die "missing: $t"; done
v=$(mcopy --version 2>/dev/null | sed -n 's/.* \([0-9]\+\.[0-9]\+\.[0-9]\+\).*/\1/p' | head -1)
[ -n "$v" ] && [ "$(printf '%s\n4.0.49\n' "$v" | sort -V | head -1)" = 4.0.49 ] ||
    die "mtools ${v:-?} is too old: 4.0.49 or newer is needed (4 KiB FAT sectors)"
[ "$(head -c 2 "$IMAGE")" = MZ ] || die "$IMAGE: not an uncompressed arm64 EFI Image"
[ "$(head -c 4 "$DTB" | od -An -tx1 | tr -d ' ')" = d00dfeed ] || die "$DTB: not a DTB"

W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
I=$W/esp.img
truncate -s $SIZE "$I"
mkfs.vfat -F 32 -S 4096 -n GTS7ESP "$I" >/dev/null
export MTOOLS_SKIP_CHECK=1
mmd -i "$I" ::/EFI ::/EFI/BOOT ::/logs
mcopy -i "$I" "$IMAGE" ::/EFI/BOOT/BOOTAA64.EFI
mcopy -i "$I" "$DTB" ::/EFI/BOOT/GTS7XL.DTB
: > "$W/ROOT"
mcopy -i "$I" "$W/ROOT" ::/EFI/BOOT/ROOT
mdir -i "$I" ::/EFI/BOOT
img2simg -s "$I" "$OUT" 4096
echo "CACHE: $OUT"
