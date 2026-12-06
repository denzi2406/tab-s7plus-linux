#!/bin/sh
# Tab S7+: msm_drv_video against software decoding, by picture content.
#   vaapi-check.sh <driver dir> <file>...
# Each file: FFmpeg VA-API hwaccel (hwdownload) vs. software, framemd5 of
# yuv420p (hash column only: timestamps differ), plus decode speed.
D=$1; shift
T=${TMPDIR:-/tmp}/vaapi-check.$$
mkdir -p $T
for f in "$@"; do
	n=$(basename "$f")
	s=$(date +%s.%N)
	LIBVA_DRIVERS_PATH=$D LIBVA_DRIVER_NAME=msm timeout 600 ffmpeg -hide_banner \
		-loglevel error -hwaccel vaapi -hwaccel_device /dev/dri/renderD128 \
		-hwaccel_output_format vaapi -i "$f" -vf hwdownload,format=nv12 \
		-pix_fmt yuv420p -f framemd5 - 2>$T/err | grep -v "^#" | awk -F, '{print $6}' > $T/hw
	e=$(date +%s.%N)
	timeout 900 ffmpeg -hide_banner -loglevel error -i "$f" -pix_fmt yuv420p \
		-f framemd5 - 2>/dev/null | grep -v "^#" | awk -F, '{print $6}' > $T/sw
	h=$(wc -l < $T/hw) w=$(wc -l < $T/sw)
	same=$(paste -d' ' $T/hw $T/sw | awk '$1 == $2' | wc -l)
	fps=$(echo "$h $s $e" | awk '{ printf "%.0f", $1 / ($3 - $2) }')
	if [ "$h" = "$w" ] && [ "$same" = "$w" ] && [ "$w" -gt 0 ]; then
		echo "PASS $n: $w frames bit-exact, $fps fps (incl. download)"
	else
		echo "FAIL $n: hw $h / sw $w frames, $same equal; $(head -c 300 $T/err | tr '\n' ' ')"
	fi
done
rm -rf $T
