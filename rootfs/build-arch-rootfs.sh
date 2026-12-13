#!/bin/bash
# Build the Arch Linux ARM root file system for the Galaxy Tab S7+ (SM-T970)
# "userdata" partition as an Android sparse image, for heimdall --USERDATA.
#
#   fakeroot rootfs/build-arch-rootfs.sh
#
# Inputs (environment, defaults in brackets):
#   TARBALL   ArchLinuxARM-aarch64-latest.tar.gz        [./ArchLinuxARM-aarch64-latest.tar.gz]
#   TARSHA    its sha256 (check the GPG signature first!) [not checked]
#   MODS      kernel modules dir, .../lib/modules/<release> (release: modules-*.tar.zst
#             or `make modules_install INSTALL_MOD_PATH=...`)          [required]
#   FW        firmware dir from tools/extract-firmware.sh            [./firmware]
#             (incl. qcom/a650_sqe.fw, a650_gmu.bin from linux-firmware)
#   CAL       speaker calibration dir (cs35l41-*.cal, tools/pack-cirrus-cal.py)
#             - without it the speakers stay muted                   [$FW/cal]
#   ALARM_PASSWORD  new password for the user alarm, at least 8 characters;
#             asked for if unset. The tarball's factory passwords (alarm/alarm,
#             root/root) never end up in the image.
#   SSHKEY    public key for root and alarm (optional). With it root's password
#             is locked; without it root gets the same password as alarm (the
#             tarball has no sudo, so su is then the only way to root).
#   SIZE      image size in bytes; the file system grows to the whole
#             partition at the first boot (x-systemd.growfs)          [16 GiB]
#   HOSTNAME_ LOCALE KEYMAP TIMEZONE                        [gts7xl en_US.UTF-8 us UTC]
#             LOCALE: a UTF-8 locale from /etc/locale.gen, or C.UTF-8;
#             KEYMAP: console keymap, e.g. de-latin1;
#             TIMEZONE: a name under /usr/share/zoneinfo, e.g. Europe/Berlin
#   XKBLAYOUT keyboard layout of the login screen and the desktop, e.g. de [us]
#   REGDOM    Wi-Fi country code (ISO 3166 alpha-2, e.g. DE, US); takes
#             effect once wireless-regdb is installed     [unset: world domain]
#   DESKTOP_USER  user for the SDDM autologin and the gts7-* notifications;
#             alarm exists in the tarball, any other name must be created on
#             the device (useradd -m -G wheel ...)                 [alarm]
#   AUTOLOGIN 1: SDDM logs DESKTOP_USER in without a password (a tablet
#             without keyboard); 0: login screen, on-screen keyboard   [1]
#   OUT       output dir                                            [./out]
#   CC        aarch64 C compiler for two small helpers   [aarch64-linux-gnu-gcc]
#
# Runs entirely under fakeroot: archive ownership is kept in fakeroot's
# database and written into the ext4 image by mke2fs -d in the same session.
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
TARBALL=${TARBALL:-$PWD/ArchLinuxARM-aarch64-latest.tar.gz}
MODS=${MODS:?set MODS to the kernel modules directory (.../lib/modules/<release>)}
FW=${FW:-$PWD/firmware}
CAL=${CAL:-$FW/cal}
OVERLAY=$REPO/rootfs/overlay
OUT=${OUT:-$PWD/out}
SIZE=${SIZE:-$((16 << 30))}
HOSTNAME_=${HOSTNAME_:-gts7xl}
LOCALE=${LOCALE:-en_US.UTF-8}
KEYMAP=${KEYMAP:-us}
XKBLAYOUT=${XKBLAYOUT:-us}
TIMEZONE=${TIMEZONE:-UTC}
REGDOM=${REGDOM:-}
DESKTOP_USER=${DESKTOP_USER:-alarm}
AUTOLOGIN=${AUTOLOGIN:-1}
CC=${CC:-aarch64-linux-gnu-gcc}
ROOT=$OUT/arch-root
IMG=$OUT/arch-userdata.img
SPARSE=$OUT/arch-userdata.sparse.img
KREL=$(basename "$MODS")

die() { echo "$*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || die "run under fakeroot"
for t in bsdtar tar mke2fs img2simg sha256sum "$CC"; do
    command -v "$t" >/dev/null || die "missing: $t"
done
tar --version 2>/dev/null | grep -q 'GNU tar' || die "tar must be GNU tar (overlay copy)"
[ -f "$TARBALL" ] || die "no $TARBALL (set TARBALL)"
[ -f "$MODS/modules.dep" ] || [ -f "$MODS/modules.order" ] ||
    die "$MODS does not look like a modules directory"
[ -d "$FW/qcom/sm8250/Samsung/gts7xlwifi" ] ||
    die "no firmware in $FW (run tools/extract-firmware.sh)"
for f in a650_sqe.fw a650_gmu.bin; do
    [ -s "$FW/qcom/$f" ] ||
        die "no $FW/qcom/$f (Adreno microcode from linux-firmware, see tools/extract-firmware.sh)"
done
case $REGDOM in '' | [A-Z][A-Z]) ;; *) die "REGDOM: a two-letter country code, e.g. DE" ;; esac
case $DESKTOP_USER in [a-z_]*) ;; *) die "DESKTOP_USER: not a user name" ;; esac
case $DESKTOP_USER in *[!a-z0-9_-]*) die "DESKTOP_USER: not a user name" ;; esac
case $AUTOLOGIN in 0 | 1) ;; *) die "AUTOLOGIN: 0 or 1" ;; esac
case $XKBLAYOUT in '' | *[!a-z,]*) die "XKBLAYOUT: an XKB layout name, e.g. de" ;; esac
if [ -n "${TARSHA:-}" ]; then
    echo "$TARSHA  $TARBALL" | sha256sum -c -
else
    echo "note: TARSHA not set - verify $TARBALL (GPG) yourself" >&2
fi

# New password for the factory accounts, asked before the long steps.
command -v openssl >/dev/null || { echo "missing: openssl" >&2; exit 1; }
[ -z "${SSHKEY:-}" ] || [ -s "$SSHKEY" ] ||
    { echo "SSHKEY: no such key file: $SSHKEY" >&2; exit 1; }
if [ -z "${ALARM_PASSWORD:-}" ]; then
    [ -t 0 ] || { echo "set ALARM_PASSWORD (new password for the user alarm)" >&2; exit 1; }
    read -rsp "New password for the user alarm: " ALARM_PASSWORD; echo >&2
    read -rsp "Repeat it: " again; echo >&2
    [ "$ALARM_PASSWORD" = "$again" ] || { echo "the passwords differ" >&2; exit 1; }
fi
[ "${#ALARM_PASSWORD}" -ge 8 ] || { echo "ALARM_PASSWORD: at least 8 characters" >&2; exit 1; }
PWHASH=$(printf '%s\n' "$ALARM_PASSWORD" | openssl passwd -6 -stdin)
unset ALARM_PASSWORD again

rm -rf "$ROOT"
mkdir -p "$ROOT"
bsdtar -xpf "$TARBALL" -C "$ROOT"

# Replace the factory passwords. root: locked if an SSH key gets in, else the
# same password as alarm.
PWHASH=$PWHASH LOCKROOT=${SSHKEY:+yes} awk -F: -v OFS=: '
    $1 == "alarm" { $2 = ENVIRON["PWHASH"]; a = 1 }
    $1 == "root" { $2 = ENVIRON["LOCKROOT"] == "yes" ? "!" : ENVIRON["PWHASH"]; r = 1 }
    { print } END { exit !(a && r) }' "$ROOT/etc/shadow" > "$ROOT/etc/shadow.new" ||
    { echo "no alarm and root in the tarball's /etc/shadow" >&2; exit 1; }
cat "$ROOT/etc/shadow.new" > "$ROOT/etc/shadow"
rm "$ROOT/etc/shadow.new"

# Our kernel's modules (the ALARM linux-aarch64 kernel stays unused).
rm -rf "$ROOT/usr/lib/modules/$KREL"
cp -r "$MODS" "$ROOT/usr/lib/modules/$KREL"
rm -f "$ROOT/usr/lib/modules/$KREL/build" "$ROOT/usr/lib/modules/$KREL/source"
chown -R 0:0 "$ROOT/usr/lib/modules/$KREL"

# Marker checked by the initramfs before it switches to this root.
echo "gts7xlwifi mainline root, built $(date -u +%Y-%m-%dT%H:%MZ)" > "$ROOT/etc/gts7-mainline-root"

# Device-specific signed firmware from the stock image (GPU zap shader, DSPs,
# video), and the generic Adreno microcode from linux-firmware: the tarball
# has no linux-firmware-qcom, and the kernel loads only uncompressed files.
mkdir -p "$ROOT/usr/lib/firmware/qcom/sm8250/Samsung"
cp -r "$FW/qcom/sm8250/Samsung/gts7xlwifi" "$ROOT/usr/lib/firmware/qcom/sm8250/Samsung/"
for f in a650_sqe.fw a650_gmu.bin; do
    [ -e "$ROOT/usr/lib/firmware/qcom/$f" ] || cp "$FW/qcom/$f" "$ROOT/usr/lib/firmware/qcom/"
done
chown -R 0:0 "$ROOT/usr/lib/firmware/qcom"
chmod -R u=rwX,go=rX "$ROOT/usr/lib/firmware/qcom"

# Speakers: Samsung's CS35L41 protection firmware (vendor image) for all four
# amps, and this tablet's factory calibration (per device, from EFS).
install -d -o 0 -g 0 "$ROOT/usr/lib/firmware/cirrus"
install -o 0 -g 0 -m 644 "$FW/cirrus/cs35l40-spk-dsp1-spk-prot.wmfw" \
    "$FW/cirrus/cs35l40-spk-dsp1-spk-prot.bin" "$ROOT/usr/lib/firmware/cirrus/"
if ls "$CAL"/cs35l41-*.cal >/dev/null 2>&1; then
    install -d -o 0 -g 0 "$ROOT/usr/lib/firmware/gts7xl"
    install -o 0 -g 0 -m 600 "$CAL"/cs35l41-*.cal "$ROOT/usr/lib/firmware/gts7xl/"
else
    echo "note: no speaker calibration in $CAL, the speakers stay muted" >&2
fi

# Sensor DSP (SLPI) libraries and registry config for hexagonrpcd, next to
# our own files in the overlay (socinfo/, README.md).
Q=$ROOT/usr/share/qcom/sm8250/Samsung/gts7xlwifi
mkdir -p "$Q/dsp" "$Q/sensors"
cp -r "$FW/dsp/sdsp" "$Q/dsp/"
cp "$FW/sensors/sns_reg.conf" "$Q/sensors/"
chmod -R u=rwX,go=rX "$Q"

# Identity and locale; locale-gen runs once at the first boot.
echo "$HOSTNAME_" > "$ROOT/etc/hostname"
[ -f "$ROOT/usr/share/zoneinfo/$TIMEZONE" ] || die "TIMEZONE: no zoneinfo/$TIMEZONE"
ln -sf "/usr/share/zoneinfo/$TIMEZONE" "$ROOT/etc/localtime"
printf 'KEYMAP=%s\nXKBLAYOUT=%s\n' "$KEYMAP" "$XKBLAYOUT" > "$ROOT/etc/vconsole.conf"
# the login screen (SDDM, KWin) takes the layout from here, as localectl writes it
mkdir -p "$ROOT/etc/X11/xorg.conf.d"
printf 'Section "InputClass"\n        Identifier "system-keyboard"\n        MatchIsKeyboard "on"\n        Option "XkbLayout" "%s"\nEndSection\n' \
    "$XKBLAYOUT" > "$ROOT/etc/X11/xorg.conf.d/00-keyboard.conf"
echo "LANG=$LOCALE" > "$ROOT/etc/locale.conf"
for l in en_US.UTF-8 "$LOCALE"; do
    case $l in C.UTF-8 | C.utf8) continue ;; esac
    # uncomment "<l> UTF-8"; fail if locale.gen has no such line
    awk -v l="$l" '{ s = $0; sub(/^#/, "", s); n = split(s, w, /[ \t]+/) }
        n >= 2 && w[1] == l && w[2] == "UTF-8" { $0 = s; f = 1 } { print } END { exit !f }' \
        "$ROOT/etc/locale.gen" > "$ROOT/etc/locale.gen.new" ||
        die "LOCALE: $l is not a UTF-8 locale in /etc/locale.gen"
    mv "$ROOT/etc/locale.gen.new" "$ROOT/etc/locale.gen"
done
cat > "$ROOT/etc/systemd/system/gts7-locale-gen.service" <<'UNIT'
[Unit]
Description=Generate the locales enabled in /etc/locale.gen (first boot)
ConditionPathExists=!/usr/lib/locale/locale-archive

[Service]
Type=oneshot
ExecStart=/usr/bin/locale-gen

[Install]
WantedBy=multi-user.target
UNIT
mkdir -p "$ROOT/etc/systemd/system/multi-user.target.wants"
ln -sf ../gts7-locale-gen.service "$ROOT/etc/systemd/system/multi-user.target.wants/"
# weekly TRIM for the UFS (the root file system has no "discard" option)
mkdir -p "$ROOT/etc/systemd/system/timers.target.wants"
ln -sf /usr/lib/systemd/system/fstrim.timer "$ROOT/etc/systemd/system/timers.target.wants/"

# 4 GB swap file behind the 8 GB zram: with zram alone, systemd-oomd closed
# programs when memory and swap were both full. Made at the first boot, because
# mke2fs -d would store a file of zeros with holes, which swapon refuses.
cat > "$ROOT/etc/systemd/system/gts7-swapfile.service" <<'UNIT'
[Unit]
Description=Swap file behind zram (created at the first boot)
After=gts7-zram.service

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/bin/sh -c '[ -f /swapfile ] || mkswap -U clear --size 4G --file /swapfile'
ExecStart=/usr/bin/swapon -p 10 /swapfile
ExecStop=/usr/bin/swapoff /swapfile

[Install]
WantedBy=multi-user.target
UNIT
mkdir -p "$ROOT/etc/systemd/system/multi-user.target.wants"
ln -sf ../gts7-swapfile.service "$ROOT/etc/systemd/system/multi-user.target.wants/"

# x-systemd.growfs: the image is smaller than userdata (128/256/512 GB models)
echo "PARTLABEL=userdata  /  ext4  rw,noatime,x-systemd.growfs  0 1" >> "$ROOT/etc/fstab"
# the ESP (kernel, DTB): mounted only to update them (gts7-trial, docs/INSTALL.md)
mkdir -p "$ROOT/boot/efi"
echo "/dev/disk/by-partlabel/cache  /boot/efi  vfat  noauto,noatime,umask=0077  0 0" >> "$ROOT/etc/fstab"

# USB NCM link to the PC (172.16.42.1 here, the PC is .2 and may share its
# internet connection). First boot: systemd-networkd; once NetworkManager is
# installed (desktop), its profile below takes over.
mkdir -p "$ROOT/etc/NetworkManager/system-connections"
cat > "$ROOT/etc/NetworkManager/system-connections/usb0-pc.nmconnection" <<'EOF'
[connection]
id=USB to PC
type=ethernet
interface-name=usb0
autoconnect=true
autoconnect-priority=10

[ethernet]

[ipv4]
method=manual
address1=172.16.42.1/24,172.16.42.2
dns=172.16.42.2;1.1.1.1;
route-metric=500

[ipv6]
method=disabled
EOF
chmod 600 "$ROOT/etc/NetworkManager/system-connections/usb0-pc.nmconnection"
cat > "$ROOT/etc/systemd/network/10-usb0.network" <<'EOF'
[Match]
Name=usb0

[Network]
Address=172.16.42.1/24
Gateway=172.16.42.2
DNS=172.16.42.2
DNS=1.1.1.1
EOF

# Device configuration (rootfs/overlay, see its README): speaker bring-up,
# Bluetooth address from EFS, module options, standby hooks, watchdogs, ...
# Files for packages installed later (desktop) simply wait for them.
# Copied as root:root without group/other write; directories that already
# exist in the tarball keep their owner and mode (/etc/polkit-1/rules.d is
# root:polkitd 750, /etc/sudoers.d 750).
tar -C "$OVERLAY" --exclude=./README.md --owner=0 --group=0 --numeric-owner \
    --mode=go-w -cf - . | tar -C "$ROOT" --no-overwrite-dir -xpf -
[ -f "$ROOT/etc/sudoers.d/10-wheel" ] && chmod 440 "$ROOT/etc/sudoers.d/10-wheel"
# Patches for the locally built packages (gts7-update).
for b in libssc libcamera ksystemstats powerdevil; do
    install -m 644 "$REPO/userspace/patches/$b"-*.patch "$ROOT/usr/local/share/gts7-pkg/$b/"
done
# Two small watchdog helpers of the overlay, from source (static, aarch64).
"$CC" -O2 -static -o "$ROOT/usr/local/sbin/gts7-iowatch" "$REPO/rootfs/src/gts7-iowatch.c"
"$CC" -O2 -static -o "$ROOT/usr/local/bin/gts7-stallcatch" "$REPO/rootfs/src/gts7-stallcatch.c"
chmod 755 "$ROOT/usr/local/sbin/gts7-iowatch" "$ROOT/usr/local/bin/gts7-stallcatch"

# The desktop user (gts7_user, /usr/local/lib/gts7-user.sh) and SDDM.
echo "GTS7_USER=$DESKTOP_USER" > "$ROOT/etc/gts7.conf"
if [ "$AUTOLOGIN" = 1 ]; then
    printf '[Autologin]\nUser=%s\nSession=plasma\n' "$DESKTOP_USER" \
        > "$ROOT/etc/sddm.conf.d/20-autologin.conf"
fi
grep -q "^$DESKTOP_USER:" "$ROOT/etc/passwd" ||
    echo "note: create $DESKTOP_USER on the device: useradd -m -G wheel,audio,video,input $DESKTOP_USER" >&2

# Wi-Fi regulatory domain (cfg80211 reads it from wireless-regdb)
if [ -n "$REGDOM" ]; then
    echo "options cfg80211 ieee80211_regdom=$REGDOM" > "$ROOT/etc/modprobe.d/gts7-regdom.conf"
fi

# Optional SSH key login for root and alarm.
if [ -n "${SSHKEY:-}" ]; then
    install -d -m 700 "$ROOT/root/.ssh"
    install -m 600 "$SSHKEY" "$ROOT/root/.ssh/authorized_keys"
    install -d -m 700 -o 1000 -g 1000 "$ROOT/home/alarm/.ssh"
    install -m 600 -o 1000 -g 1000 "$SSHKEY" "$ROOT/home/alarm/.ssh/authorized_keys"
fi

# ext4; the file stays sparse on the PC.
rm -f "$IMG" "$SPARSE"
truncate -s "$SIZE" "$IMG"
mke2fs -q -t ext4 -L archroot -b 4096 -E lazy_itable_init=1,lazy_journal_init=1 -d "$ROOT" "$IMG"
# -s: holes become DONT_CARE (otherwise the whole image is written as zeros)
img2simg -s "$IMG" "$SPARSE" 4096
ls -la "$SPARSE"
