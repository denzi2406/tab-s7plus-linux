# Installation

Read this page completely before you start.

> **What you lose:** unlocking the bootloader **wipes the tablet** and trips
> the Knox e-fuse **for good**: Samsung Pay, Secure Folder, Samsung Pass and
> similar features stop working, even after going back to stock firmware.
> The warranty may be affected. Android is replaced: this installation
> overwrites `boot`, `vbmeta`, `cache` and `userdata`. You can return to
> Android at any time by flashing the stock firmware.

**Supported model: SM-T970 only** (Galaxy Tab S7+ Wi-Fi, codename
`gts7xlwifi`). The LTE/5G models (SM-T975, SM-T976, SM-T978) have a modem
and different hardware details. They are untested, and the device tree
here is for the T970.

## Overview

```
BOOT      Mu-Silicium UEFI          (built by you: BUILDING.md#uefi)
  └─ CACHE    ESP (FAT32)           EFI/BOOT/BOOTAA64.EFI = kernel, GTS7XL.DTB, ROOT flag
       └─ built-in initramfs        mounts userdata, or stays in diagnostics mode
            └─ USERDATA  Arch Linux ARM + KDE Plasma
VBMETA    verification disabled
DTBO, RECOVERY, EFS, ...   untouched (stock)
```

## What you need

- A Linux PC with: `heimdall` (2.x, e.g. [Grimler's fork](https://git.sr.ht/~grimler/Heimdall)
  or your distribution's package), android-tools (`simg2img`, `img2simg`,
  `lpunpack`, `avbtool`), `lz4`, `zstd`, e2fsprogs, dosfstools, mtools 4.0.49 or
  newer, `fakeroot`, `bsdtar`, `openssl`, `gcc-aarch64-linux-gnu`, `python3`,
  `curl`, `gpg`, and the tools for the UEFI build ([BUILDING.md](BUILDING.md#uefi)).
- A USB-C data cable.
- The **stock firmware** for your tablet ([FIRMWARE.md](FIRMWARE.md)). Keep it:
  it is also your way back.
- The files of a [release](../../../releases): `Image-*`, `sm8250-samsung-gts7xlwifi-stage15.dtb`,
  `modules-*.tar.zst`, optionally `msm_drv_video.so`. Check them with
  `sha256sum -c SHA256SUMS`.
- Time. The bootloader may refuse custom images for about a week after
  unlocking (step 1).

## 1. Unlock the bootloader

1. Android: Settings → About tablet → Software information → tap *Build
   number* 7 times. Then Developer options → enable **OEM unlocking**. Connect
   to the internet first: the switch may only appear after the tablet has
   checked in with Samsung.
2. Power off. Hold **Volume Up + Volume Down** and plug in the USB cable
   connected to the PC: the download mode warning screen appears.
   **Long-press Volume Up** to enter the device unlock mode and confirm. The
   tablet is wiped and reboots into Android.
3. Set Android up again **with an internet connection**, and check that
   *OEM unlocking* is still on (greyed out).
4. Wait. On the tested tablet, the bootloader refused custom images for about
   seven days after unlocking (Knox Guard check). In download mode the top
   lines show the state: **`OEM LOCK: OFF (U)`** with `KG STATUS` no longer
   `CHECKING` means you can flash. If a flash fails with a **red** line
   *"Custom Binary(...) Blocked By OEM Lock"*, flash the stock `vbmeta`,
   `dtbo` and `recovery` back (or the whole stock firmware), keep using
   Android online, and try again later. Do not long-press Volume Up in
   download mode again on an unlocked tablet: that offers to re-lock it,
   which wipes it.

## 2. Build the images (on the PC)

1. **Firmware**: `tools/extract-firmware.sh BL_*.tar.md5 AP_*.tar.md5 firmware`
   ([FIRMWARE.md](FIRMWARE.md)).
2. **UEFI**: `mu-gts7xl-boot-v2.img` and `vbmeta-disabled.img`
   ([BUILDING.md](BUILDING.md#uefi)).
3. **ESP**:
   ```sh
   tools/make-esp.sh Image-7.3.0-rc7-gts7-64 sm8250-samsung-gts7xlwifi-stage15.dtb esp.sparse.img
   ```
4. **Root file system** ([BUILDING.md](BUILDING.md#root-file-system)):
   ```sh
   mkdir mods && zstd -dc modules-7.3.0-rc7-gts7-64.tar.zst | tar -C mods -xf -
   fakeroot env MODS=$PWD/mods/lib/modules/7.3.0-rc7-gts7-64 FW=$PWD/firmware \
       SSHKEY=$HOME/.ssh/id_ed25519.pub TIMEZONE=Europe/Berlin XKBLAYOUT=us \
       rootfs/build-arch-rootfs.sh
   ```
   It asks for a new password for the user `alarm` (the image's only user).
   With `SSHKEY`, root can only log in with that key. Without it, root gets
   the same password.

## 3. Flash

Power off the tablet. Hold **Volume Up + Volume Down** and plug in the
cable; at the warning screen, press **Volume Up** (short) to continue into
download mode. Then flash everything **in one heimdall session** (download
mode accepts only one session; to run another, restart download mode):

```sh
heimdall flash --VBMETA vbmeta-disabled.img --BOOT mu-gts7xl-boot-v2.img \
    --CACHE esp.sparse.img --USERDATA out/arch-userdata.sparse.img
```

USERDATA takes a few minutes. After any download-mode flash, the tablet
first starts the **stock recovery** once ("RebootRecoveryAfterOdinDL"):
choose **Reboot system now**.

Leave `DTBO` and `RECOVERY` stock: the UEFI image needs the stock DTBO.

## 4. First boot

Mu-Silicium starts the kernel from the ESP, the kernel console scrolls by,
and a text login follows (the image has no desktop yet). Log in as `alarm`, or over the
network:

**USB network.** The tablet is `172.16.42.1` on a USB network (NCM). On the
PC, give the new USB interface `172.16.42.2/24`. To give the tablet
internet access through the PC:

```sh
# on the PC; usb0 = the tablet's interface (see `ip link`), wlan0 = your uplink
sudo ip addr add 172.16.42.2/24 dev usb0 && sudo ip link set usb0 up
sudo sysctl -w net.ipv4.ip_forward=1
sudo iptables -t nat -A POSTROUTING -s 172.16.42.0/24 -o wlan0 -j MASQUERADE
ssh alarm@172.16.42.1        # or root@ with the SSHKEY
```

Become root (`su`, the tarball has no sudo yet). Then set up pacman and install
the desktop:

```sh
pacman-key --init && pacman-key --populate archlinuxarm
pacman -Syu
pacman -S --needed plasma-meta sddm plasma-keyboard konsole dolphin kate ark \
    gwenview okular spectacle networkmanager bluez-utils sudo wireless-regdb \
    alsa-utils iw python libnotify mesa vulkan-freedreno libva-utils \
    pipewire-libcamera libcamera-ipa gst-plugin-libcamera firefox mpv \
    noto-fonts noto-fonts-emoji geoclue gpsd
systemctl enable sddm NetworkManager bluetooth
reboot
```

The image logs `alarm` in automatically (no keyboard is needed on a
tablet). Build the image with `AUTOLOGIN=0` for a login screen with an
on-screen keyboard. `alarm` is in `wheel`, and `/etc/sudoers.d/10-wheel`
allows sudo for that group.

Then:

1. **Speakers**: install the calibration ([FIRMWARE.md](FIRMWARE.md#speaker-calibration)).
   Until then the speakers stay muted.
2. **Sensors** (auto-rotation, auto-brightness): build hexagonrpcd and the
   patched libssc ([BUILDING.md](BUILDING.md#userspace-patches)), then
   `systemctl enable --now hexagonrpcd-sdsp`.
3. **Cameras**: the patched libcamera ([BUILDING.md](BUILDING.md#userspace-patches)).
   The cameras work without it, with poor exposure.
4. **Hardware video decoding**: copy `msm_drv_video.so` to `/usr/lib/dri/`
   (or `sh vaapi-msm/install.sh`). See [vaapi-msm/README.md](../vaapi-msm/README.md).
5. **GPS**: [tools/gnss/README.md](../tools/gnss/README.md).
6. **Wi-Fi country**: build with `REGDOM=XX`, or later
   `echo "options cfg80211 ieee80211_regdom=XX" > /etc/modprobe.d/gts7-regdom.conf`.

The battery stops charging at 80 % (`gts7-charge-limit`; change it in
System Settings → Power Management, or set `charge_control_end_threshold`).
For a single full charge, use "Charge to 100% Once" in the battery popup
(needs the patched powerdevil, see
[BUILDING.md](BUILDING.md#userspace-patches)).

## Updating the kernel

Kernel and device tree are files on the ESP (`/boot/efi`, mounted only when
needed). `gts7-trial` makes a test boot safe: if the new kernel does not come
up and confirm within 5 minutes (no display, no network, a hang),
`gts7-trial-guard.service` puts the previous files back and restarts. If the
test boot crashes or is reset, the next boot does that.

```sh
# as root on the tablet, with Image, DTB and modules tarball of the new release
zstd -dc modules-<release>.tar.zst | tar -C /usr -xf -    # -> /usr/lib/modules/<release>
depmod -a <release>
mount /boot/efi
cd /boot/efi/EFI/BOOT
cp BOOTAA64.EFI BOOTAA64.PRV && cp GTS7XL.DTB GTS7XL.PRV
cp ~/Image-<release> BOOTAA64.EFI && cp ~/sm8250-samsung-gts7xlwifi-stage15.dtb GTS7XL.DTB
sync && cd / && umount /boot/efi
gts7-trial arm BOTH
reboot
# back up and working:
gts7-trial ok
```

Keep the previous release's module directory until the new one is
confirmed: the fallback boots the old kernel. Use `arm IMAGE` or `arm DTB`
when only one of them changed.

## If it does not boot

- **No kernel output, or straight back to download mode:** the BOOT
  image or vbmeta is wrong. Flash them again, or flash the stock `boot` and
  `vbmeta` to get back to stock.
- **The kernel starts but no root:** the initramfs stays in **diagnostics
  mode** when `EFI/BOOT/ROOT` is missing on the ESP or `userdata` holds no
  usable root (`/etc/gts7-mainline-root` and systemd). It shows a heartbeat on
  screen and offers telnet on `172.16.42.1` over USB (`telnet 172.16.42.1`;
  also a shell on port 2323). Its log is on the ESP in `logs/`.
- **Back to Android:** flash the complete stock firmware (BL, AP, CP if
  present, CSC) with heimdall or Odin. Use `CSC_` (not `HOME_CSC_`): `userdata`
  is formatted for Android again.
- Known problems: [KNOWN-ISSUES.md](KNOWN-ISSUES.md).
