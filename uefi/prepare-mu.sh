#!/bin/bash
# Galaxy Tab S7+ (SM-T970): add the gts7xl device to a Mu-Silicium checkout,
# so that `python3 build_uefi.py -d gts7xl -r DEBUG` builds Mu-gts7xl.img.
#
#   uefi/prepare-mu.sh <Mu-Silicium dir> <UEFIReader output dir> <stock boot.img>
#
#   Mu-Silicium dir   git clone --recursive https://github.com/Project-Silicium/Mu-Silicium
#                     (tested at 3aa95a72, Binaries = Device-Binaries a1501e0c)
#   UEFIReader output the Qualcomm UEFI drivers of the stock bootloader, from
#                     https://github.com/WOA-Project/UEFIReader:
#                       tar -xOf BL_*.tar.md5 xbl.elf.lz4 | lz4 -dc > xbl.elf
#                       dotnet UEFIReader.dll xbl.elf uefireader-out
#                     (a BOOT.XF.3.2-00278-SM8250-2 directory appears in it)
#   stock boot.img    tar -xOf AP_*.tar.md5 boot.img.lz4 | lz4 -dc > boot.img
#
# What it does:
#   Binaries/gts7xl        the UEFIReader drivers; five of them get the patches
#                          Project-Silicium made for the S20 FE (Binaries/r8q,
#                          same Qualcomm build, see its README): power button,
#                          UFS cache coherence, TZ applet, USB
#   Platforms/Samsung/gts7xlPkg, Resources/Configs/gts7xl.toml   (this repo)
#   Resources/DTBs/gts7xl.dtb   the stock DTB section; the build appends it,
#                          make-boot-image.sh drops it again and puts the
#                          stock DTB section into the header v2 image
# Nothing of it is redistributed: the drivers come from your own firmware.
set -euo pipefail

MU=${1:?usage: $0 <Mu-Silicium dir> <UEFIReader output dir> <stock boot.img>}
UR=${2:?usage: $0 <Mu-Silicium dir> <UEFIReader output dir> <stock boot.img>}
STOCK=${3:?usage: $0 <Mu-Silicium dir> <UEFIReader output dir> <stock boot.img>}
HERE=$(cd "$(dirname "$0")" && pwd)
TP=$HERE/../tools/transfer-patch.py
[ -f "$TP" ] || TP=$HERE/../transfer-patch.py	# working tree layout
PKG=$HERE/gts7xlPkg
[ -d "$PKG" ] || PKG=$HERE/../../mainline/mu-full/Platforms/Samsung/gts7xlPkg
TOML=$HERE/gts7xl.toml
[ -f "$TOML" ] || TOML=$HERE/../../mainline/mu-full/Resources/Configs/gts7xl.toml
PATCHED="ButtonsDxe/ButtonsDxe DALSYSDxe/DALSYSDxe TzDxe/TzDxeLA UsbConfigDxe/UsbConfigDxe UsbMsdDxe/UsbMsdDxe"

die() { echo "$*" >&2; exit 1; }
[ -f "$MU/build_uefi.py" ] || die "$MU: not a Mu-Silicium checkout"
R=$MU/Binaries/r8q
[ -f "$R/QcomPkg/Drivers/TzDxe/TzDxeLA.patched.efi" ] ||
    die "$MU/Binaries/r8q missing: git submodule update --init Binaries"
# the UEFIReader directory that holds DXE.inc (the BOOT.XF.* one, or $UR itself)
G=$(find "$UR" -maxdepth 2 -name DXE.inc -printf '%h\n' | head -1)
[ -n "$G" ] || die "$UR: no DXE.inc (UEFIReader output expected)"
case $G in *BOOT.XF.3.2-00278-SM8250-2*) ;;
*) echo "note: $G is not BOOT.XF.3.2-00278-SM8250-2, the r8q patches may not fit" >&2 ;; esac

D=$MU/Binaries/gts7xl
rm -rf "$D"
cp -r "$G" "$D"
for p in $PATCHED; do
    b=${p#*/}
    python3 "$TP" "$R/QcomPkg/Drivers/$p.efi" "$R/QcomPkg/Drivers/$p.patched.efi" \
        "$D/QcomPkg/Drivers/$p.efi" "$D/QcomPkg/Drivers/$p.patched.efi"
    grep -q "PE32|$b\\.efi|" "$D/QcomPkg/Drivers/$p.inf" || die "$p.inf: no PE32|$b.efi| line"
    sed -i "s/PE32|$b\\.efi|/PE32|$b.patched.efi|/" "$D/QcomPkg/Drivers/$p.inf"
done

mkdir -p "$MU/Platforms/Samsung" "$MU/Resources/Configs" "$MU/Resources/DTBs"
rm -rf "$MU/Platforms/Samsung/gts7xlPkg"
cp -r "$PKG" "$MU/Platforms/Samsung/gts7xlPkg"
cp "$TOML" "$MU/Resources/Configs/gts7xl.toml"
python3 "$HERE/bootimg-parts.py" dtb "$STOCK" "$MU/Resources/DTBs/gts7xl.dtb"
echo "ready: cd $MU && python3 build_uefi.py -d gts7xl -r DEBUG, then uefi/make-boot-image.sh"
