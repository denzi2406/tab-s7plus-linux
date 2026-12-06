# Firmware

The tablet needs signed Qualcomm firmware (DSPs, video, GPU zap shader),
Samsung's speaker firmware and a few per-device files. None of these may be
redistributed, so none of them are in this repository or its releases. You
extract them from **Samsung's stock firmware for your tablet** and from the
tablet itself.

## 1. Stock firmware package

Download the full stock firmware for the SM-T970 (for example with
[Frija](https://github.com/SlackingVeteran/frija) or
[samloader](https://github.com/martinetd/samloader), or from a firmware
site). Take the release that is installed on your tablet, or a newer one;
you need the same package anyway to go back to Android. You need two files
from it:

- `BL_T970....tar.md5` (bootloader: DSP, video and GPU firmware)
- `AP_T970....tar.md5` (system: speaker firmware, sensor configuration, UEFI
  build inputs, GPS runtime)

Tested with **T970XXS7DXH1** (Android 13). Any release since Android 11 should
work, but only that one has been checked.

## 2. Extract

```sh
tools/extract-firmware.sh BL_T970*.tar.md5 AP_T970*.tar.md5 firmware
```

Needs: `tar`, `lz4`, `simg2img` and `lpunpack` (android-tools; or set
`LPUNPACK=` to another lpunpack, e.g. the Python one), `debugfs` (e2fsprogs),
a C compiler (it builds `tools/pil-squasher`), `curl`, and **mtools 4.0.49 or
newer** (the NON-HLOS image is a FAT with 4 KiB sectors; with older mtools
the script needs root for a loop mount). It needs about 20 GB of free space
for a short time, for the unpacked super image.

Result (`firmware/`, this is what `rootfs/build-arch-rootfs.sh` takes as `FW`):

| File | From | Used by |
|---|---|---|
| `qcom/sm8250/Samsung/gts7xlwifi/adsp.mbn` | BL: NON-HLOS | audio DSP (speakers, microphones) |
| `.../cdsp.mbn` | BL: NON-HLOS | compute DSP |
| `.../slpi.mbn` | BL: NON-HLOS | sensor DSP (accelerometer, light sensor) |
| `.../venus.mbn` | BL: NON-HLOS | video decoder (iris) |
| `.../cvpss.mbn` | BL: NON-HLOS | computer-vision core |
| `.../a650_zap.mbn` | BL: NON-HLOS | GPU zap shader (GPU in secure mode) |
| `qcom/a650_sqe.fw`, `qcom/a650_gmu.bin` | linux-firmware (download, fixed SHA-256) | GPU microcode |
| `cirrus/cs35l40-spk-dsp1-spk-prot.{wmfw,bin}` | AP: vendor | speaker amplifier DSP (speaker protection) |
| `dsp/sdsp/*` | BL: dspso | sensor DSP libraries, served by hexagonrpcd |
| `sensors/sns_reg.conf` | AP: vendor | sensor registry (one path changed for mainline) |
| `SHA256SUMS` | | |

The `.mbn` files are made with pil-squasher from the split `.mdt`/`.bNN`
files, because the mainline remoteproc drivers load single files.

The Wi-Fi and Bluetooth firmware (QCA6390) is not extracted: it comes from
Arch's `linux-firmware-atheros` package, which is in the root file system.

## 3. Per-device files (from the tablet)

Two things are specific to each tablet and are stored in its EFS
partitions. They are only read; nothing ever writes to EFS.

### Speaker calibration

The four speaker amplifiers are calibrated at the factory. Without the
calibration the speaker protection would run on wrong values, so the
speakers **stay muted** until it is installed (Bluetooth audio works
anyway).

The calibration is read once on the tablet, after the first boot:

```sh
# on the tablet, as root
debugfs -R "rdump /cirrus /root" /dev/disk/by-partlabel/sec_efs
ls /root/cirrus        # rdc_cal, vsc_cal, isc_cal, temp_cal and the _r, _b, _br variants
```

Copy `/root/cirrus` to your PC, pack it, and copy the result back:

```sh
# on the PC
tools/pack-cirrus-cal.py cirrus cal       # writes cal/gts7xl/cs35l41-{fl,fr,rl,rr}.cal
scp cal/gts7xl/*.cal root@172.16.42.1:/usr/lib/firmware/gts7xl/
```

Then make sure `/usr/lib/firmware/gts7xl/` is `root:root` with mode 600 and
reboot. If you already have the files when you build the image, pass them as
`CAL=cal/gts7xl` to `rootfs/build-arch-rootfs.sh`.

### Bluetooth address

Samsung stores the Bluetooth address in EFS (`/bluetooth/bt_addr`). The
`gts7-bt-addr.service` in the overlay reads it at every boot. Nothing to do.

## 4. Built from your firmware, not shipped

The UEFI image and the GPS runtime also contain Qualcomm and Samsung
binaries. They are built from the same stock package:

- UEFI: [BUILDING.md](BUILDING.md#uefi) (needs `xbl.elf` from BL and `boot.img` from AP)
- GPS: [tools/gnss/README.md](../tools/gnss/README.md) (needs AP)
