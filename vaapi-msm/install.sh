#!/bin/sh
# Tab S7+: install or remove msm_drv_video.so (VA-API -> iris V4L2 bridge).
# Once installed, libva loads it for the msm render node in every VA-API
# client (VLC, mpv --hwdec=vaapi, Firefox, Chromium, FFmpeg -hwaccel vaapi).
#
#   sh install.sh [remove]        as root, on the tablet
# Builds from src/ next to this script (needs make, gcc, libva). Needs kernel
# patches 0011 (iris decode order) and 0012 (iris firmware error log) in the
# running kernel.
set -e
SRC=$(cd "$(dirname "$0")" && pwd)/src
DST=/usr/lib/dri/msm_drv_video.so
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 1; }
if [ "$1" = remove ]; then
	rm -f $DST
	echo "removed $DST"
	exit 0
fi
make -C "$SRC"
install -m 755 "$SRC/msm_drv_video.so" $DST
echo "installed $DST"
if command -v vainfo >/dev/null; then
	vainfo --display drm --device /dev/dri/renderD128 2>&1 | grep -E "Driver version|VAProfileH264" || true
fi
