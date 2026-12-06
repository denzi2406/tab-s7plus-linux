#!/bin/bash
# Galaxy Tab S7+ (SM-T970): build the runtime for the GPS receiver from your
# own stock firmware. The receiver (Broadcom BCM47531) only measures; the
# position engine is Samsung's closed Android gpsd. This script takes gpsd,
# the bionic linker and the 27 libraries it needs out of the AP package and
# makes a tree that rootfs/overlay/usr/local/sbin/gts7-gnss-run runs in a
# chroot. These are Samsung/Google binaries: the result is for your own
# tablet, do not redistribute it.
#
#   tools/gnss/make-gnss-root.sh <AP_*.tar.md5> [out file]   [./gts7-gnss-root.tar.gz]
#
# SYSTEM_IMG and VENDOR_IMG (both raw ext4) skip unpacking the super image if
# you have them already. Tested with T970XXS7DXH1 (Android 13); other
# Android 13 releases should work, older ones are untested.
#
# Needs: tar, lz4, simg2img, lpunpack (or LPUNPACK=...), debugfs, unzip,
# readelf, python3; ~20 GB free for the unpacked super image (removed again).
#
# On the tablet (as root):
#   mkdir -p /opt/gts7-gnss && tar -xzf gts7-gnss-root.tar.gz -C /opt/gts7-gnss
#   systemctl restart gts7-nmea-hub     # gts7-gnss starts when a client connects
set -euo pipefail

AP=${1:?usage: $0 <AP_*.tar.md5> [out file]}
OUTF=$(realpath -m "${2:-$PWD/gts7-gnss-root.tar.gz}")
HERE=$(cd "$(dirname "$0")" && pwd)
LPUNPACK=${LPUNPACK:-lpunpack}

die() { echo "$*" >&2; exit 1; }
need() { command -v "$1" >/dev/null || die "missing: $1"; }
for t in tar debugfs unzip readelf python3; do need $t; done
[ -n "${SYSTEM_IMG:-}" ] && [ -n "${VENDOR_IMG:-}" ] || {
    need lz4; need simg2img; need "$LPUNPACK"; [ -f "$AP" ] || die "no $AP"; }

WORK=$(mktemp -d "${TMPDIR:-/tmp}/gts7-gnss.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
ROOT=$WORK/root

# --- system and vendor images -------------------------------------------------
if [ -n "${SYSTEM_IMG:-}" ] && [ -n "${VENDOR_IMG:-}" ]; then
    SYS=$SYSTEM_IMG VEN=$VENDOR_IMG
else
    echo "AP: super.img -> system, vendor (a few minutes)"
    tar -xOf "$AP" super.img.lz4 | lz4 -dc > "$WORK/super.sparse"
    simg2img "$WORK/super.sparse" "$WORK/super.raw"
    rm -f "$WORK/super.sparse"
    mkdir -p "$WORK/lp"
    "$LPUNPACK" -p system -p vendor "$WORK/super.raw" "$WORK/lp"
    rm -f "$WORK/super.raw"
    SYS=$WORK/lp/system.img VEN=$WORK/lp/vendor.img
fi
[ -f "$SYS" ] || die "no system image"
[ -f "$VEN" ] || die "no vendor image"

# --- APEX payloads: bionic (runtime) and libc++/libcrypto (conscrypt) ---------
apex_get() {	# apex_get <name in /system/apex> <dest>
    debugfs -R "dump \"/system/apex/$1\" \"$2\"" "$SYS" 2>/dev/null
    [ -s "$2" ] || die "system.img: no /system/apex/$1"
}
apex_get com.android.runtime.apex "$WORK/runtime.apex"
unzip -p "$WORK/runtime.apex" apex_payload.img > "$WORK/runtime.img"
apex_get com.google.android.conscrypt_compressed.apex "$WORK/conscrypt.capex"
# a compressed APEX holds the real one as "original_apex"
unzip -p "$WORK/conscrypt.capex" original_apex > "$WORK/conscrypt.apex"
unzip -p "$WORK/conscrypt.apex" apex_payload.img > "$WORK/conscrypt.img"
rm -f "$WORK"/*.apex "$WORK/conscrypt.capex"

# --- gpsd and its libraries ---------------------------------------------------
python3 "$HERE/collect-runtime.py" "$SYS" "$VEN" "$WORK/runtime.img" "$WORK/conscrypt.img" "$ROOT"
L=$ROOT/system/lib64/libhardware_legacy.so
python3 "$HERE/patch-wakelock.py" "$L" "$L.new"
mv "$L.new" "$L"
mkdir -p "$ROOT"/{dev,proc,sys,run,data/vendor/gps,system/bin,vendor/etc/gnss}
ln -sfn /apex/com.android.runtime/bin/linker64 "$ROOT/system/bin/linker64"
install -m 644 "$HERE/gps-linux.xml" "$ROOT/vendor/etc/gnss/gps-linux.xml"
chmod 755 "$ROOT/vendor/bin/hw/gpsd" "$ROOT/apex/com.android.runtime/bin/linker64"

tar --owner=0 --group=0 -czf "$OUTF" -C "$ROOT" .
echo "$OUTF: $(tar -tzf "$OUTF" | grep -vc '/$') files"
