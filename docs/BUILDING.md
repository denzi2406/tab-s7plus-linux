# Building

Everything the [releases](../../../releases) contain can be rebuilt from this
repository plus your stock firmware. The UEFI image and the root file system
are **always** built by you, because they contain firmware that cannot be
redistributed.

Host: any x86_64 or arm64 Linux. The release kernel was built on Ubuntu 24.04
with `gcc-aarch64-linux-gnu` 14; GCC 15 works too.

- [Kernel](#kernel) (Image, modules, device tree)
- [UEFI](#uefi) (Mu-Silicium, the BOOT partition)
- [ESP](#esp) (the CACHE partition)
- [Root file system](#root-file-system) (the USERDATA partition)
- [Userspace patches](#userspace-patches) (sensors, cameras, GPU statistics, Firefox video)
- [VA-API driver](#va-api-driver)

## Kernel

Base: Linux **v7.3-rc7**.

```sh
git clone --depth 1 -b v7.3-rc7 https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git
cd linux
patch -p1 < ../tab-s7plus-linux/kernel/patches/gts7-all-changes-vs-v7.3-rc7.patch
```

`gts7-all-changes-vs-v7.3-rc7.patch` is the authoritative patch: all changes
in one file (new drivers, device tree, fixes). The numbered patches
(`0001-…` to `0027-…`) show the individual topics for review. They are not
a series that applies on its own, and some topics (0013 to 0016) are only in
the combined patch.

What the patch adds, roughly: the AMSA24VU01 panel (DSC, 120 Hz) and the
display takeover from the bootloader, STM FTS touch, the Wacom pen, the
CS35L41 speakers on the ADSP, microphones, Samsung's charger stack (MAX77705
charger, fuel gauge and USB-C, PCA9468 direct charger, sec_battery), the
Book Cover keyboard (pogo), cameras (S5K3M5, S5K4HA, S5K5E9, DW9807 focus
motor), the GNSS standby line, standby (SoC sleep) fixes, plus fixes in msm
DRM/DP, iris, ath11k, MHI, UFS and fastrpc.

### Initramfs

The kernel has a small built-in initramfs (`kernel/initramfs/init`, adapted
from [r8q-arch](https://github.com/sam-bee/r8q-arch)). It mounts the root on
`userdata`, or stays in a diagnostics mode (see [INSTALL.md](INSTALL.md#if-it-does-not-boot)).
It needs a static aarch64 busybox in `kernel/initramfs/bin/busybox`. The
release uses Debian's `busybox-static` 1.37.0 (arm64):

```sh
cd tab-s7plus-linux/kernel/initramfs
# download busybox-static_1.37.0-*_arm64.deb from packages.debian.org, then:
dpkg-deb -x busybox-static_*_arm64.deb deb      # or: ar x + tar -xf data.tar.xz
mkdir -p bin && cp deb/usr/bin/busybox bin/busybox
```

### Configure and build

```sh
K=$PWD/tab-s7plus-linux/kernel
mkdir -p build
cp $K/config/gts7_defconfig build/.config
# absolute paths of the initramfs directory and its device node list
./scripts/config --file build/.config --set-str INITRAMFS_SOURCE \
    "$K/initramfs $K/initramfs/devnodes"
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- O=build olddefconfig
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- O=build -j"$(nproc)" \
    Image modules qcom/sm8250-samsung-gts7xlwifi-stage15.dtb
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- O=build \
    modules_install INSTALL_MOD_PATH=$PWD/modules-stage INSTALL_MOD_STRIP=1
```

Results: `build/arch/arm64/boot/Image` (uncompressed, EFI stub; it is
`EFI/BOOT/BOOTAA64.EFI` on the ESP), `build/arch/arm64/boot/dts/qcom/sm8250-samsung-gts7xlwifi-stage15.dtb`
(`EFI/BOOT/GTS7XL.DTB`) and `modules-stage/lib/modules/<release>`.

The kernel command line is built in (`CONFIG_CMDLINE`, forced). It contains
`dtb=/EFI/BOOT/GTS7XL.DTB`, so the EFI stub loads the device tree from the
ESP. `CONFIG_LOCALVERSION` (`-gts7-64` in the release) names the module
directory: change it for your own builds.

**Device tree:** the board was brought up in stages, and each
`sm8250-samsung-gts7xlwifi-stageN.dts` includes the previous one plus one
feature. **`-stage15` is the complete one.** The base
`sm8250-samsung-gts7xlwifi.dts` and the lower stages are kept for bisecting.

### Install a new kernel on the running tablet

See [INSTALL.md](INSTALL.md#updating-the-kernel) (`gts7-trial` boots the new
kernel once and falls back automatically if it does not come up).

### Rebuild a single module on the tablet

A change in one driver that is a module needs no new kernel.
`tools/build-module.sh` builds it on the tablet for the running kernel and
compares the result with the installed one:

```sh
sudo pacman -S --needed base-devel bc
tools/build-module.sh ../linux drivers/samsung/sec-gts7-power.ko   # prints the path of the result
```

Install it with the same fallback as a new kernel. If the boot is not
confirmed within 5 minutes, or ends in a crash, the old file comes back:

```sh
M=$(modinfo -n sec_gts7_power)        # as root
cp -p $M $M.PRV
install -m 644 <result> $M.TMP && mv $M.TMP $M
gts7-trial arm FILES $M
reboot
# back up and working:
gts7-trial ok
```

The release kernel is built with GCC 14, the tablet has a newer GCC. The
configuration and the data structures are the same. Build the whole kernel if
a change touches headers that the kernel itself uses.

## UEFI

The Samsung bootloader (ABL) only boots Android boot images. Its
replacement for this port is [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium)
(Project Mu UEFI for Snapdragon devices) in the BOOT partition. It starts the
kernel from the ESP like a PC. `uefi/gts7xlPkg` is the device package for it,
written for this port. The Qualcomm UEFI drivers it needs come from **your**
stock bootloader, so the image cannot be shipped.

You need: Mu-Silicium and its build requirements (see its README),
[UEFIReader](https://github.com/WOA-Project/UEFIReader)
(.NET), `avbtool` (android-tools) and AOSP's public AVB test key.

```sh
git clone --recursive https://github.com/Project-Silicium/Mu-Silicium
# tested at Mu-Silicium 3aa95a72, Device-Binaries a1501e0c

# the stock UEFI drivers, from the BL package
tar -xOf BL_T970*.tar.md5 xbl.elf.lz4 | lz4 -dc > xbl.elf
dotnet UEFIReader.dll xbl.elf uefireader-out

# the stock boot image, from the AP package
tar -xOf AP_T970*.tar.md5 boot.img.lz4 | lz4 -dc > boot.img

tab-s7plus-linux/uefi/prepare-mu.sh Mu-Silicium uefireader-out boot.img
(cd Mu-Silicium && python3 build_uefi.py -d gts7xl -r DEBUG)

# AOSP's public AVB test key (googlesource serves files base64-encoded)
curl -s "https://android.googlesource.com/platform/external/avb/+/refs/heads/main/test/data/testkey_rsa4096.pem?format=TEXT" |
    base64 -d > testkey_rsa4096.pem
tab-s7plus-linux/uefi/make-boot-image.sh Mu-Silicium boot.img testkey_rsa4096.pem out
```

`prepare-mu.sh` copies the drivers to `Binaries/gts7xl`. It applies to five
of them the binary patches that Project Silicium made for the Galaxy S20 FE
(same SoC, same Qualcomm UEFI build `BOOT.XF.3.2-00278-SM8250-2`): power
button, UFS cache coherence, TZ applet, USB. It also adds the device package
and config. `make-boot-image.sh` repacks Mu's image as a header-v2 boot image
with the stock DTB section (the ABL insists on it, and the stock DTBO
partition stays untouched). It then signs it for the unlocked ABL
(`tools/sign-samsung-bootimg.py`).

Output in `out/`: `mu-gts7xl-boot-v2.img` (for BOOT) and
`vbmeta-disabled.img` (for VBMETA).

## ESP

The EFI system partition lives in the 400 MiB `cache` partition, which
Linux does not otherwise use. It is FAT32 with 4096-byte sectors, and it has
to be an Android sparse image, because download mode refuses raw FAT
images.

```sh
tools/make-esp.sh Image-7.3.0-rc7-gts7-64 sm8250-samsung-gts7xlwifi-stage15.dtb esp.sparse.img
```

Contents: `EFI/BOOT/BOOTAA64.EFI` (kernel), `EFI/BOOT/GTS7XL.DTB`,
`EFI/BOOT/ROOT` (empty flag: boot the root on userdata) and `logs/` (the
initramfs writes its log there). Needs `mkfs.vfat`, mtools 4.0.49 or newer,
and `img2simg`.

## Root file system

`rootfs/build-arch-rootfs.sh` turns the official Arch Linux ARM aarch64
tarball into a sparse ext4 image for `userdata`. It adds the kernel
modules, the firmware, the overlay ([rootfs/README.md](../rootfs/README.md))
and new passwords. The image has no desktop yet: that is installed on the
tablet ([INSTALL.md](INSTALL.md#4-first-boot)).

```sh
curl -LO http://os.archlinuxarm.org/os/ArchLinuxARM-aarch64-latest.tar.gz
curl -LO http://os.archlinuxarm.org/os/ArchLinuxARM-aarch64-latest.tar.gz.sig
gpg --keyserver keyserver.ubuntu.com --recv-keys 68B3537F39A313B3E574D06777193F152BDBE6A6
gpg --verify ArchLinuxARM-aarch64-latest.tar.gz.sig

mkdir mods && zstd -dc modules-7.3.0-rc7-gts7-64.tar.zst | tar -C mods -xf -
fakeroot env MODS=$PWD/mods/lib/modules/7.3.0-rc7-gts7-64 FW=$PWD/firmware \
    SSHKEY=$HOME/.ssh/id_ed25519.pub TIMEZONE=Europe/Berlin LOCALE=en_US.UTF-8 \
    KEYMAP=us XKBLAYOUT=us REGDOM=DE \
    tab-s7plus-linux/rootfs/build-arch-rootfs.sh
```

All inputs are documented at the top of the script (`ALARM_PASSWORD`,
`SSHKEY`, `DESKTOP_USER`, `AUTOLOGIN`, `SIZE`, ...). It asks for the new
password of the user `alarm` if `ALARM_PASSWORD` is not set. The tarball's
factory passwords never end up in the image. Output:
`out/arch-userdata.sparse.img` (16 GiB file system, which grows to the whole
partition at the first boot).

Needs: `fakeroot`, `bsdtar`, GNU `tar`, `mke2fs` (e2fsprogs), `img2simg`,
`openssl`, and an aarch64 C compiler (`CC=`, default `aarch64-linux-gnu-gcc`,
for two small watchdog helpers in `rootfs/src`).

## Userspace patches

`userspace/patches/` has fixes for Arch packages. libssc, libcamera,
ksystemstats and powerdevil are built **on the tablet** as normal packages (official Arch
recipe plus the patches) into a local repository, `[gts7]`, which pacman
prefers over the official ones. A plain `pacman -Syu` therefore never puts the
stock build back. Set it up once, after the desktop packages are installed:

```sh
sudo pacman -S --needed arch-install-scripts git
sudo gts7-update setup     # build, enable [gts7], install the patched builds
```

The first build takes about 40 minutes and the build area about 4 GB. Builds
are limited to three jobs and 2.5 GB of memory, and need 3.5 GB free to start:
without these limits the compilers can fill the 8 GB and the desktop gets
closed.

From then on, update with `sudo gts7-update`. It rebuilds the patched packages
first when a new version is out, updates the system, and checks the tablet.

| Command | What it does |
|---|---|
| `gts7-update status` | patched packages: installed, built from, official version |
| `gts7-update check` | patched packages, kept firmware, kernel modules and own programs still intact? |
| `gts7-update rollback` | downgrade what the last update upgraded |
| `gts7-update build --force` | rebuild all patched packages |

Pacman hooks stop an upgrade while a rebuild is missing or the battery is
nearly empty, and a daily timer builds new versions ahead of time while the
tablet is on the charger. The Wi-Fi and Bluetooth firmware that comes from
`linux-firmware` is copied to `/usr/lib/firmware/updates/`, so a firmware
update cannot change it under the running kernel.

| Patches | Package | Without them |
|---|---|---|
| `hexagonrpc-da7a374-0001-map-registry-dir.patch` | [hexagonrpc](https://github.com/linux-msm/hexagonrpc) at da7a374, not packaged: build with meson, `--prefix=/usr/local` (installs `hexagonrpcd` and its systemd units) | no sensors (the sensor DSP cannot read its registry) |
| `libssc-0.4.4-000{1..4}-*.patch` | libssc 0.4.4 (`/usr/lib/libssc.so.2`) | light sensor values wrong, sensor events wake the tablet from standby, iio-sensor-proxy can crash, or hang at 100 % of a CPU core when a sensor does not answer after boot |
| `libcamera-0.7.2-000{1..4}-*.patch` | libcamera 0.7.2 (`libcamera.so`, soft-ISP IPA) | wrong gain/black level for the Samsung sensors, slow auto exposure, colour cast from clipped pixels |
| `ksystemstats-6.8.3-0001-adreno-gpu.patch` | ksystemstats 6.8.3 (only `ksystemstats_plugin_gpu.so`) | no GPU usage in System Monitor |
| `powerdevil-6.8.4-0001-charge-to-100-once.patch` | powerdevil 6.8.4 (battery applet) | no "Charge to 100% Once" button in the battery popup |
| `ffmpeg-9.1-libreelec-0001-v4l2-drmprime.patch`, `ffmpeg-9.1-0002-v4l2-default-timebase.patch` | a separate FFmpeg 9.1 in `/opt/ffmpeg-v4l2drm`, used only by Firefox (`/usr/local/bin/firefox`) | Firefox decodes H.264/HEVC through VA-API instead (vaapi-msm), or in software |

hexagonrpc and FFmpeg are not packages: build them like their Arch
counterparts, with the patches on top.

## VA-API driver

`vaapi-msm/` builds `msm_drv_video.so`, a VA-API driver that drives the iris
decoder through its V4L2 stateful interface (H.264, HEVC Main, VP9 profile
0). Build and install on the tablet:

```sh
sh vaapi-msm/install.sh          # as root; needs make, gcc, libva
```

The release has a prebuilt `msm_drv_video.so` for `/usr/lib/dri/`. Details:
[vaapi-msm/README.md](../vaapi-msm/README.md).
