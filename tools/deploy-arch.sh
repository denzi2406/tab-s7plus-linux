#!/bin/bash
# Install kernel, modules and DTB into the running Arch Linux on the Galaxy Tab S7+.
#
# usage: tools-local/deploy-arch.sh <build dir> <dtb name> [--reboot]
#   e.g. tools-local/deploy-arch.sh mainline/build-arch sm8250-samsung-gts7xlwifi-stage4.dtb --reboot
#
# Modules come from <build dir>/../modules-stage (make modules_install
# INSTALL_MOD_PATH=../modules-stage INSTALL_MOD_STRIP=1). The ESP (PARTLABEL
# "cache", mounted at /boot/efi via fstab) keeps the previous files as *.PRV.
set -euo pipefail

BUILD=${1:?build dir}
DTB=${2:?dtb name}
REBOOT=${3:-}
# GTS7_HOST overrides the USB address, e.g. GTS7_HOST=root@<tablet IP> for Wi-Fi
HOST=${GTS7_HOST:-root@172.16.42.1}
# one host key for all of the tablet's addresses
SSHOPT=(-o HostKeyAlias=172.16.42.1)
IMAGE=$BUILD/arch/arm64/boot/Image
DTBFILE=$BUILD/arch/arm64/boot/dts/qcom/$DTB
MODSTAGE=$(dirname "$BUILD")/modules-stage/lib/modules

test -f "$IMAGE" && test -f "$DTBFILE" || { echo "missing Image or $DTB" >&2; exit 1; }
KREL=$(ls "$MODSTAGE")
test "$(echo "$KREL" | wc -l)" = 1 || { echo "need exactly one release in $MODSTAGE" >&2; exit 1; }
echo "kernel release $KREL, $(find "$MODSTAGE/$KREL" -name '*.ko*' | wc -l) modules"

scp -q "${SSHOPT[@]}" "$IMAGE" "$HOST:/tmp/Image"
scp -q "${SSHOPT[@]}" "$DTBFILE" "$HOST:/tmp/GTS7XL.DTB"
# --no-same-owner: files must end up root-owned, whatever the PC user is.
tar -C "$MODSTAGE" --exclude="$KREL/build" --exclude="$KREL/source" -czf - "$KREL" |
    ssh "${SSHOPT[@]}" "$HOST" "set -e; rm -rf /usr/lib/modules/$KREL.new; mkdir /usr/lib/modules/$KREL.new;
        tar -C /usr/lib/modules/$KREL.new --no-same-owner -xzf -;
        chown -R root:root /usr/lib/modules/$KREL.new; chmod 755 /usr/lib/modules/$KREL.new"

IMG_SHA=$(sha256sum "$IMAGE" | cut -d' ' -f1)
DTB_SHA=$(sha256sum "$DTBFILE" | cut -d' ' -f1)
ssh "${SSHOPT[@]}" "$HOST" "set -e
    cd /usr/lib/modules
    rm -rf $KREL.old
    [ -d $KREL ] && mv $KREL $KREL.old
    mv $KREL.new/$KREL $KREL && rmdir $KREL.new
    depmod -a $KREL
    mountpoint -q /boot/efi || mount /boot/efi
    cd /boot/efi/EFI/BOOT
    cp BOOTAA64.EFI BOOTAA64.PRV; cp GTS7XL.DTB GTS7XL.PRV
    cp /tmp/Image BOOTAA64.NEW; cp /tmp/GTS7XL.DTB GTS7XL.NEW; sync
    [ \"\$(sha256sum BOOTAA64.NEW | cut -d' ' -f1)\" = $IMG_SHA ]
    [ \"\$(sha256sum GTS7XL.NEW | cut -d' ' -f1)\" = $DTB_SHA ]
    mv BOOTAA64.NEW BOOTAA64.EFI; mv GTS7XL.NEW GTS7XL.DTB; sync
    ls -l
    cd /; umount /boot/efi
    echo installed: \$(ls /usr/lib/modules/$KREL | head -3 | tr '\n' ' ')"

if [ "$REBOOT" = --reboot ]; then
    ssh "${SSHOPT[@]}" "$HOST" "systemctl reboot" || true
    echo rebooting
fi
