#!/bin/bash
# Galaxy Tab S7+ (SM-T970, gts7xlwifi): collect the firmware the mainline
# port needs. Most of it comes from Samsung's stock firmware package (the BL_
# and AP_ .tar.md5 files of one release, e.g. from SamFw/Frija - any T970
# release since Android 11 should do; tested: T970XXS7DXH1). Only the generic
# Adreno 650 microcode comes from linux-firmware: it is downloaded from
# git.kernel.org and checked against fixed SHA-256 sums, unless LINUX_FIRMWARE
# points to a local linux-firmware tree. Nothing is written to the tablet.
#
#   tools/extract-firmware.sh <BL_*.tar.md5> <AP_*.tar.md5> [out dir]   [./firmware]
#
# Needs: tar, lz4, simg2img and lpunpack (android-tools; or set LPUNPACK to
# another lpunpack), debugfs (e2fsprogs), a C compiler for tools/pil-squasher,
# curl (unless LINUX_FIRMWARE is set), and mtools >= 4.0.49 for the NON-HLOS
# image (its FAT has 4 KiB sectors); without mtools it is loop-mounted, which
# needs root. Free space: ~20 GB for the unpacked super image (removed again).
#
# Output (what rootfs/build-arch-rootfs.sh takes as FW):
#   qcom/sm8250/Samsung/gts7xlwifi/{adsp,cdsp,slpi,venus,cvpss,a650_zap}.mbn
#   qcom/a650_sqe.fw, qcom/a650_gmu.bin   (linux-firmware)
#   cirrus/cs35l40-spk-dsp1-spk-prot.{wmfw,bin}, ...-calib.bin  (speaker DSP)
#   dsp/sdsp/*                      (sensor DSP libraries, for hexagonrpcd)
#   sensors/sns_reg.conf            (sensor registry config, revision path fixed)
#   SHA256SUMS
# The speaker calibration is per device (EFS) and comes from
# tools/pack-cirrus-cal.py, see docs/FIRMWARE.md.
set -euo pipefail

BL=${1:?usage: $0 <BL_*.tar.md5> <AP_*.tar.md5> [out dir]}
AP=${2:?usage: $0 <BL_*.tar.md5> <AP_*.tar.md5> [out dir]}
OUT=${3:-$PWD/firmware}
HERE=$(cd "$(dirname "$0")" && pwd)
LPUNPACK=${LPUNPACK:-lpunpack}
WORK=$OUT/.work
SoC=qcom/sm8250/Samsung/gts7xlwifi
# linux-firmware tag and the files' SHA-256 (unchanged since 2021)
LFW_TAG=20260622
LFW_URL=https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain
LFW_FILES="c863ceac3a823af215205d7803776bfdc68098c2c2a5d2fd05b4aa77cd336b4b qcom/a650_sqe.fw
df79fa8482fcc7587bb239b9c9e2b24bce4729893b990fe3f82b30da8175b01c qcom/a650_gmu.bin"

die() { echo "$*" >&2; exit 1; }
need() { command -v "$1" >/dev/null || die "missing: $1"; }
need tar; need lz4; need simg2img; need "$LPUNPACK"; need debugfs; need cc; need sha256sum
[ -n "${LINUX_FIRMWARE:-}" ] || need curl
[ -f "$BL" ] || die "no $BL"
[ -f "$AP" ] || die "no $AP"
mkdir -p "$OUT" "$WORK"
OUT=$(cd "$OUT" && pwd)
WORK=$OUT/.work
cleanup() {
    if mountpoint -q "$WORK/mnt" 2>/dev/null; then umount "$WORK/mnt" || return; fi
    [ -n "${KEEP:-}" ] || rm -rf "$WORK"
}
trap cleanup EXIT

# --- linux-firmware: Adreno 650 microcode (the kernel needs it uncompressed) --
echo "linux-firmware: a650_sqe.fw, a650_gmu.bin"
mkdir -p "$OUT/qcom"
while read -r sum f; do
    rm -f "$OUT/$f"
    if [ -n "${LINUX_FIRMWARE:-}" ]; then
        cp "$LINUX_FIRMWARE/$f" "$OUT/$f"
    else
        curl -sSfL --retry 3 -o "$OUT/$f" "$LFW_URL/$f?h=$LFW_TAG"
    fi
    echo "$sum  $OUT/$f" | sha256sum -c --quiet - ||
        { rm -f "$OUT/$f"; die "$f: SHA-256 mismatch"; }
done <<< "$LFW_FILES"

# --- pil-squasher (BSD-3, tools/pil-squasher): .mdt + .bNN -> one .mbn -------
cc -O2 -o "$WORK/pil-squasher" "$HERE/pil-squasher/pil-squasher.c"

# --- BL: NON-HLOS (signed DSP/video/GPU firmware), dspso (DSP libraries) -----
echo "BL: NON-HLOS.bin, dspso.bin"
tar -xOf "$BL" NON-HLOS.bin.lz4 | lz4 -dc > "$WORK/NON-HLOS.bin"
tar -xOf "$BL" dspso.bin.lz4 | lz4 -dc > "$WORK/dspso.bin"

rm -rf "$WORK/non-hlos"
mkdir -p "$WORK/non-hlos"
if command -v mcopy >/dev/null &&
   MTOOLS_SKIP_CHECK=1 mcopy -s -n -i "$WORK/NON-HLOS.bin" ::/image "$WORK/non-hlos/" 2>/dev/null; then
    :
elif [ "$(id -u)" = 0 ]; then
    mkdir -p "$WORK/mnt"
    mount -o loop,ro "$WORK/NON-HLOS.bin" "$WORK/mnt"
    cp -r "$WORK/mnt/image" "$WORK/non-hlos/"
    umount "$WORK/mnt"
else
    die "NON-HLOS.bin: needs mtools >= 4.0.49 (4 KiB FAT sectors) or root"
fi
IMG=$(find "$WORK/non-hlos" -maxdepth 2 -type d -iname image | head -1)
[ -n "$IMG" ] || die "NON-HLOS: no image/ directory"
mkdir -p "$OUT/$SoC"
for fw in adsp cdsp slpi venus cvpss a650_zap; do
    # pil-squasher wants lowercase .mdt/.bNN names: copy them under those
    rm -rf "$WORK/pil"
    mkdir -p "$WORK/pil"
    find "$IMG" -maxdepth 1 -type f \( -iname "$fw.mdt" -o -iname "$fw.b[0-9][0-9]" \) |
        while read -r f; do
            n=${f##*/}
            cp "$f" "$WORK/pil/${n,,}"
        done
    [ -f "$WORK/pil/$fw.mdt" ] || die "NON-HLOS: $fw.mdt not found"
    rm -f "$OUT/$SoC/$fw.mbn"
    # a missing .bNN segment is only a warning in pil-squasher: make it fatal
    if ! "$WORK/pil-squasher" "$OUT/$SoC/$fw.mbn" "$WORK/pil/$fw.mdt" 2> "$WORK/pil.err" ||
       [ -s "$WORK/pil.err" ]; then
        cat "$WORK/pil.err" >&2
        rm -f "$OUT/$SoC/$fw.mbn"
        die "NON-HLOS: $fw: pil-squasher failed"
    fi
done
rm -rf "$WORK/pil" "$WORK/pil.err"

rm -rf "$OUT/dsp"
mkdir -p "$OUT/dsp"
debugfs -R "rdump /sdsp \"$OUT/dsp\"" "$WORK/dspso.bin" 2>/dev/null
[ -n "$(ls -A "$OUT/dsp/sdsp" 2>/dev/null)" ] || die "dspso: no sdsp/ files"
rm -f "$WORK/NON-HLOS.bin" "$WORK/dspso.bin"

# --- AP: super -> vendor (speaker DSP firmware, sensor config) ----------------
echo "AP: super.img -> vendor (a few minutes)"
tar -xOf "$AP" super.img.lz4 | lz4 -dc > "$WORK/super.sparse"
simg2img "$WORK/super.sparse" "$WORK/super.raw"
rm -f "$WORK/super.sparse"
rm -rf "$WORK/lp"
mkdir -p "$WORK/lp"
"$LPUNPACK" -p vendor "$WORK/super.raw" "$WORK/lp"
rm -f "$WORK/super.raw"
VENDOR=$WORK/lp/vendor.img
[ -f "$VENDOR" ] || VENDOR=$(ls "$WORK"/lp/vendor*.img 2>/dev/null | head -1)
[ -n "$VENDOR" ] && [ -f "$VENDOR" ] || die "super: no vendor partition"

# vendor is ext4 on these releases
vget() {	# vget <path in vendor> <dest>
    rm -f "$2"
    debugfs -R "dump -p \"$1\" \"$2\"" "$VENDOR" 2>/dev/null
    [ -s "$2" ] || { rm -f "$2"; return 1; }
}
vfind() {	# vfind <dir in vendor> <name>: full path of the file, if there
    debugfs -R "ls -p \"$1\"" "$VENDOR" 2>/dev/null | awk -F/ -v n="$2" '$6 == n { print n }' |
        head -1 | sed "s|^|$1/|"
}

mkdir -p "$OUT/cirrus" "$OUT/sensors"
for f in cs35l40-spk-dsp1-spk-prot.wmfw cs35l40-spk-dsp1-spk-prot.bin \
         cs35l40-spk-dsp1-spk-prot-calib.bin; do
    p=$(vfind /firmware "$f")
    [ -n "$p" ] || p=$(vfind /firmware/cirrus "$f")
    if [ -z "$p" ] || ! vget "$p" "$OUT/cirrus/$f"; then
        rm -f "$OUT/cirrus/$f"
        case $f in *-calib.bin) echo "note: $f not in vendor" >&2 ;;
        *) die "vendor: $f not found" ;; esac
    fi
done
vget /etc/sensors/sns_reg_config "$WORK/sns_reg_config" ||
    die "vendor: /etc/sensors/sns_reg_config not found"
# Samsung's board-revision file is not there under mainline; the DSP reads
# what hexagonrpcd serves from socinfo/ instead
sed 's|file=revision=/sys/class/sensors/ssc_core/ssc_hw_rev|file=revision=/sys/devices/soc0/revision|' \
    "$WORK/sns_reg_config" > "$OUT/sensors/sns_reg.conf"

(cd "$OUT" && find . -path ./.work -prune -o -type f ! -name SHA256SUMS -print | sort |
    xargs -d '\n' sha256sum > SHA256SUMS)
echo "done: $OUT ($(grep -c . "$OUT/SHA256SUMS") files)"
