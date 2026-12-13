#!/bin/bash
# Rebuild one kernel module on the tablet, for the kernel that is running.
#
# usage: tools/build-module.sh <linux tree> <module> [build dir]
#   e.g. tools/build-module.sh ~/linux drivers/samsung/sec-gts7-power.ko
#
# <linux tree> is v7.3-rc7 with the port's patch applied (docs/BUILDING.md).
# Takes the configuration of the running kernel and needs no kernel build: a
# minute the first time, seconds after that. The result is compared with the
# installed module. It is not installed: see docs/BUILDING.md.
set -euo pipefail
export LC_ALL=C LANGUAGE= KBUILD_BUILD_USER=gts7 KBUILD_BUILD_HOST=tablet

TREE=$(realpath "${1:?linux tree}")
MOD=${2:?module, e.g. drivers/samsung/sec-gts7-power.ko}
OUT=$(realpath -m "${3:-$TREE-build}")
REL=$(uname -r)
BASE=$(make -s -C "$TREE" kernelversion)
[ "${REL#"$BASE"}" != "$REL" ] || { echo "the tree is $BASE, the running kernel $REL" >&2; exit 1; }

# 3 jobs and a memory limit: more can make systemd-oomd close the desktop
kmake() {
	systemd-run --user --scope -q --slice=background.slice \
		-p MemoryMax=3G -p MemorySwapMax=1G nice -n 10 \
		make -s -j3 -C "$TREE" ARCH=arm64 LOCALVERSION= O="$OUT" "$@"
}

mkdir -p "$OUT"
zcat /proc/config.gz > "$OUT/.config"
# LSUI and GCC_PLUGINS: off in the release kernel, its compiler had neither
"$TREE/scripts/config" --file "$OUT/.config" --set-str INITRAMFS_SOURCE "" \
	--set-str LOCALVERSION "${REL#"$BASE"}" --disable LOCALVERSION_AUTO \
	--disable ARM64_LSUI --disable GCC_PLUGINS
kmake olddefconfig
kmake modules_prepare
# no Module.symvers without a kernel build: the symbols are checked below
kmake KBUILD_MODPOST_WARN=1 "$MOD" 2>&1 | grep -E 'error:|\*\*\*' || true
[ -f "$OUT/$MOD" ] || { echo "the build failed" >&2; exit 1; }
objcopy --strip-debug "$OUT/$MOD" "$OUT/$(basename "$MOD")"
NEW=$OUT/$(basename "$MOD")

bad=0
fail() { echo "PROBLEM: $*" >&2; bad=1; }
size() { readelf -SW "$1" | sed -n 's/.*this_module *PROGBITS *[0-9a-f]* [0-9a-f]* \([0-9a-f]*\).*/\1/p'; }
OLD=$(modinfo -n "$(basename "$MOD" .ko | tr - _)" 2>/dev/null || true)
if [ -f "$OLD" ]; then
	[ "$(modinfo -F vermagic "$NEW")" = "$(modinfo -F vermagic "$OLD")" ] || fail "other vermagic than $OLD"
	[ "$(size "$NEW")" = "$(size "$OLD")" ] || fail "struct module differs from the running kernel's"
fi
for u in $(nm -u "$NEW" | awk '{print $2}'); do
	grep -q " $u\b" /proc/kallsyms || fail "symbol $u is not in the running kernel (or its module is not loaded)"
done
[ $bad = 0 ] || exit 1
echo "$NEW"
