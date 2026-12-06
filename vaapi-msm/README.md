# vaapi-msm: VA-API driver for the SM8250 video decoder

`msm_drv_video.so` gives every VA-API client (Firefox, mpv `--hwdec=vaapi`,
VLC, FFmpeg `-hwaccel vaapi`) hardware decoding on the
Snapdragon 865. libva loads it by itself for the msm render node, so apps
need no setting.

The decoder (Qualcomm iris) only has a V4L2 *stateful* interface: it takes a
plain bitstream and manages references itself. VA-API is *stateless*: the
app parses the stream and sends parameter buffers. The driver translates:
it rebuilds the bitstream (parameter sets and slice headers from the VA
buffers) and lets the decoder write straight into the app's surfaces
(dma-buf, zero copy). The full design is in [PLAN.md](PLAN.md).

| Codec | Profiles | Notes |
|---|---|---|
| H.264 | Constrained Baseline, Main, High | no FMO/ASO, no `pic_order_cnt_type` 1 (the app falls back to software) |
| HEVC | Main | not Main 10 |
| VP9 | Profile 0 | up to 4K |

Output was checked bit-exact against software decoding, including the JCT-VC
HEVC conformance streams (71 of 74). A 4K HEVC stream decodes at about
100 fps.

## Requirements

- Kernel patches `0011-iris-decode-order` (decode-order output, which VA-API
  needs) and `0012-iris-firmware-error-log`. Both are in the release kernel.
- libva 2.x.

## Install

On the tablet, as root:

```sh
sh install.sh            # builds src/ (make, gcc, libva headers) into /usr/lib/dri
sh install.sh remove
vainfo                   # lists the profiles above
```

or copy the release's prebuilt `msm_drv_video.so` to `/usr/lib/dri/`.

Firefox: VA-API is on by default with a working driver. Check in
`about:support` → Media. mpv: `mpv --hwdec=vaapi`.

## Tests

`tests/vaapi-check.sh` compares hardware and software decoding frame by frame
(FFmpeg). `tests/vdec-order.c` checks the kernel's decode-order control.

If the decoder firmware gets stuck (rare, logged by patch 0012), reload the
driver: `modprobe -r qcom_iris && modprobe qcom_iris`.

Licence: MIT ([LICENSE](LICENSE)).
