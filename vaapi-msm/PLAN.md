# VA-API driver for the SM8250 video decoder (iris) — plan

Status 2026-11-29 06:10: **phase 0 done** (kernel decode-order control, patch
gts7-bringup/patches/0011-iris-decode-order.patch, module installed on the tablet
over kernel #62; test `tests/vdec-order.c`). **Phase 1 done** 06:25: `src/` builds
msm_drv_video.so on the tablet (/root/src/vaapi-msm/src, `make`); vainfo with
`LIBVA_DRIVERS_PATH=<dir>` lists H264 CB/Main/High VLD (libva picks "msm" from the
render node by itself). Not installed in /usr/lib/dri yet. **Phase 2 works** 06:10:
H.264 via FFmpeg `-hwaccel vaapi` + hwdownload bit-exact with software on all
test streams (tests/vaapi-check.sh). **Phase 3 core works** 06:45: udmabuf surfaces
in the iris NV12 layout, decoder writes into them (CAPTURE DMABUF), DRM PRIME
export; mpv --hwdec=vaapi (EGL dmabuf interop, Wayland) shows the right picture.
2.7K60 GoPro in mpv: 69 % of one core (vaapi-copy) vs 240 % software.
**Firmware wedge found + fixed in the driver (see phase 5 notes).** Next: VLC,
GStreamer, Firefox checks; then install (phase 6). **VP9 profile 0 works** 07:10
(bit-exact on libvpx alt-ref / odd-size / error-resilient streams). **HEVC Main
works** 11:05 (phase 4 below): 93 of 97 test streams bit-exact incl. the
JCT-VC conformance streams (71 of 74), 4K at 101 fps. **Installed** 11:05;
**VP9 4K firmware stall solved** 13:40 (kernel patch 0012, phase 5 notes).

## Why

The decoder (Qualcomm "iris", VPU2, HFI gen1) is only reachable through V4L2
stateful mem2mem (`/dev/video6` decoder, `/dev/video8` encoder). Desktop apps
expect VA-API, so they decode in software:

| App | today |
|---|---|
| Firefox | HW, via /opt/ffmpeg-v4l2drm (LibreELEC DRM-PRIME patch), zero copy |
| mpv | `--hwdec=v4l2m2m-copy` only: copy-back, drops ~40 % at 2.7K60 |
| VLC 3 | software only. `--avcodec-codec=h264_v4l2m2m` gives NO pictures (black) |
| Chromium/Brave | software (V4L2 only in ChromeOS builds; ARM builds may lack VA-API too) |
| Flatpaks | software (own runtimes) |

A libva backend that translates VA-API into V4L2 stateful calls would give all
VA-API clients hardware decoding. Named `msm_drv_video.so` (in /usr/lib/dri),
libva loads it automatically for the msm render node, without any app setting.

Measured decoder speed (ffmpeg v4l2m2m, 1080p): H.264 15x, HEVC 20x, VP9 14x
real time, output bit-exact with software.

## Feasibility findings

- **Split mode**: with NV12 (or QC08C/P010) capture, iris keeps the reference
  frames in internal DPB buffers and writes a separate output picture (OPB)
  into the CAPTURE buffer (`iris_split_mode_enabled()`, iris_utils.c). So
  CAPTURE buffers are never references: the decoder can write straight into
  the app's VA surface.
- **DMABUF**: both queues support `VB2_MMAP | VB2_DMABUF` (iris_vidc.c), so
  VA surfaces can be dma-bufs imported as CAPTURE buffers (zero copy).
- **Output order**: display order by default (firmware DPB bumping). VA-API
  expects the picture in the target surface right after vaEndPicture
  (decode order); with display order, vaSyncSurface could wait for input the
  app only sends after the sync -> deadlock. The firmware supports decode
  order: `HFI_PROPERTY_PARAM_VDEC_OUTPUT_ORDER` 0x1203005 =
  `HFI_OUTPUT_ORDER_DECODE` 0x1000002 (venus/hfi_helper.h; venus/vdec.c ~703
  sets it for `V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE` + delay 0). iris
  has neither the define nor the control -> **kernel patch needed** (phase 0).
- Tablet: libva 2.24.1 + headers (`/usr/include/va/va_backend.h`),
  libva-utils (vainfo), FFmpeg 9.1 with the vaapi hwaccel (first test client).
  Other drivers present: radeonsi/nouveau/r600/virtio_gpu/d3d12 (Mesa).

## The core problem: stateless API on a stateful decoder

VA-API clients parse the bitstream themselves and send per picture: picture
parameters, IQ matrices, slice parameters and the slice data, and they manage
the DPB and output order. The stateful decoder wants a plain Annex-B
bitstream and does all of that itself. The driver therefore:

1. **Rebuilds the bitstream** per vaEndPicture: parameter sets (when changed)
   + every slice NAL with a start code, from the VA slice data buffers
   (FFmpeg vaapi_h264.c passes the whole NAL unit incl. header; check
   `slice_data_offset`/`slice_data_bit_offset` semantics per client).
2. **Ignores the VA reference lists** (the decoder uses the ones in the
   bitstream), and maps outputs back to surfaces by the V4L2 timestamp
   (timestamp = VASurfaceID of the target).
3. With decode order, each frame comes out right after its decode.

### H.264 parameter sets

Synthesize SPS/PPS from `VAPictureParameterBufferH264` (seq_fields,
pic_fields, widths in MBs, num_ref_frames, QP offsets), `VAIQMatrixBufferH264`
(write explicit scaling lists) and the VAConfig profile. Gaps:
- profile_idc/level not passed: use the config profile, level 5.2.
- **PPS num_ref_idx_l0/l1_default_active not passed**: slices without
  `num_ref_idx_active_override_flag` use the PPS default. Parse the start of
  each slice header (first_mb, slice_type, pps_id, frame_num, ... up to the
  override flag; all fields known from the synthesized SPS/PPS) and set the
  PPS default from the slice's active count when the flag is 0.
- pic_order_cnt_type 1 (offset_for_ref_frame[]) and FMO/ASO are not
  representable: reject the config/picture (client falls back to software).
- Cropping not needed (clients crop themselves).

### HEVC (hardest, phase 4)

VA HEVC parameters do not carry the SPS short-term RPS sets that slices may
reference by index. Done (src/hevc.c): the rebuilt SPS has no RPS sets, every
slice header gets an explicit st_ref_pic_set() built from VA's
ReferenceFrames (all pictures the RPS keeps, split by POC, used = RPS_ST_CURR_*
flags; the order inside each half follows from the POCs, so the decoder builds
the same lists); the old set is skipped with `st_rps_bits` (or parsed when it
is explicit and not predicted), the rest of the header is copied bit by bit
and the slice data byte-aligned behind it. VPS/SPS/PPS as for H.264 (scaling
lists in the PPS, tiles with explicit sizes, deblocking control always on,
7 sub-layers declared since NAL units keep their TemporalId).

### VP9 / VP8 (phase 3, easier)

The VA slice data is the whole compressed frame incl. the uncompressed header:
feed it as is. Check show_existing_frame and superframe handling (the client
splits superframes), and resolution changes (V4L2 source-change event).

## Architecture

- `VADriverVTable` (va_backend.h): Initialize/Terminate,
  QueryConfigProfiles/Entrypoints/Attributes, Create/DestroyConfig,
  CreateSurfaces2/DestroySurfaces, QuerySurfaceAttributes, Create/DestroyContext,
  Create/Map/Unmap/DestroyBuffer, Begin/Render/EndPicture, SyncSurface,
  QuerySurfaceStatus, QueryImageFormats, Create/Derive/Get/DestroyImage,
  ExportSurfaceHandle (`VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2`).
- Context = one V4L2 decoder instance (find /dev/video* with driver
  "qcom-iris" and the M2M decoder caps); OUTPUT = bitstream (MMAP), CAPTURE =
  the surfaces (DMABUF import).
- Surfaces: NV12 dma-bufs from /dev/dma_heap/system (or msm GEM) with the
  iris stride/scanline alignment (query via G_FMT on CAPTURE after the
  source-change event; stride likely 128-aligned, scanlines 32), exportable
  to EGL/Vulkan (EGL_EXT_image_dma_buf_import on freedreno).
- CPU readback path first (vaDeriveImage/GetImage via mmap of the dma-buf),
  zero copy second.

## Phases and tests

0. **Kernel**: iris decode-order control (V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY
   (_ENABLE), gen1 property in `iris_hfi_gen1_session_set_config_params`
   decoder props, iris_hfi_gen1_command.c ~1051; define in
   iris_hfi_gen1_defines.h). Test: small V4L2 program, B-frame stream, check
   CAPTURE timestamps come back in decode order. Build on the Mac
   (vaapi needs no kernel rebuild after that).
   **Done 2026-11-29:** iris is a module, built on the ThinkPad against
   build-gts7 and swapped at runtime. `tests/vdec-order <node> <file.h264>
   <0|1> [hashes]` (one access unit per buffer, timestamp = decode index):
   order=1 gives monotonic timestamps (0 steps back) for x264 -bf 3 720p and
   the 1080p clip, order=0 the old display order; per input the same picture
   (luma hash) in both modes; H.264/HEVC/VP9 v4l2m2m still bit-exact.
   Decode order for HEVC/VP9 not tested yet (needs an HEVC/IVF splitter).
1. Driver skeleton: `vainfo` lists H264 ConstrainedBaseline/Main/High VLD.
   **Done 2026-11-29.** The V4L2 driver name is `iris_driver` (the sysfs
   name is qcom-iris-decoder); the decoder is found by QUERYCAP + an
   OUTPUT format H264. All mandatory vtable entries exist (libva refuses a
   driver without them), the decoding ones return UNIMPLEMENTED.
2. H.264 decode, CPU readback: `ffmpeg -hwaccel vaapi -hwaccel_device
   /dev/dri/renderD128 -i X -vf hwdownload,format=nv12 -f framemd5` == software
   for /root/vdec/test-1080p-h264.mp4 and the 2.7K60 GoPro file
   (~/Videos/GH010169.MP4). Seek tests.
   **Done 2026-11-29 (first run bit-exact):** src/h264.c (SPS/PPS from VA
   params: always profile_idc 100 + level 5.2, PPS num_ref_idx defaults from
   the VA slice params of slices without override, explicit scaling lists in
   the PPS - VA lists are raster order, verified with x264 cqm=jvt),
   src/v4l2dec.c (decoder instance, decode order, tags = frame counter as
   30 fps timestamps; iris returns failed pictures with timestamp 0 -> the
   driver charges them to the oldest pending picture), surfaces are malloc'd
   NV12, decoded pictures copied in. `tests/vaapi-check.sh <drvdir> <files>`:
   PASS for test-1080p-h264.mp4 (300), x264 720p with cqm=jvt, slices=4,
   baseline CAVLC, weightp=2/weightb, refs 8 + b-pyramid (90 each).
   Rejected (client falls back): interlaced, POC type 1, non-4:2:0, >8 bit.
3. Zero copy: ExportSurfaceHandle; mpv `--hwdec=vaapi`, VLC (vaapi + gl
   output), GStreamer `va` plugin, check the picture (not only the load!).
   **Core done 2026-11-29:** surfaces = memfd + /dev/udmabuf (uaccess ACL for
   the desktop user; /dev/dma_heap/system is root-only) with iris' layout
   (stride ALIGN(w,128), Y scanlines ALIGN(h,32), UV scanlines
   ALIGN(scanlines/2,16), size ALIGN 4K); setup_capture compares G_FMT with
   that and uses CAPTURE DMABUF (31 fixed buffer indices per context, one
   per surface, queued right before its access unit; index 31 = drain), else
   MMAP + copy (forced with MSM_DRV_VIDEO_COPY=1). CPU access brackets with
   DMA_BUF_IOCTL_SYNC. Export: one NV12 layer or R8 + GR88 layers, linear.
   Results: vaapi-check bit-exact, 1080p 108 fps incl. download (copy mode
   34-71); mpv 2.7K60 real time; mpv --hwdec=vaapi --vo=gpu-next
   --gpu-context=wayland: EGL import OK, window screenshot (IPC
   screenshot-to-file ... window) = software frame. FFmpeg hwmap to Vulkan
   crashes inside turnip (libvulkan_freedreno) on hwdownload - not checked
   further (mpv/Firefox use EGL).
4. VP9, VP8, then HEVC.
   **VP9 profile 0 done 2026-11-29:** slice data = whole frame, passed as it
   is. Hidden frames (show_frame 0, alt-refs): iris outputs no picture for
   them in decode order, and FFmpeg shows them later via show_existing_frame
   without calling the driver. So they are decoded without a CAPTURE buffer,
   the driver tracks the 8 reference slots (refresh_frame_flags from the
   uncompressed header) and, when the client syncs/maps such a surface, sends
   the one-byte show_existing_frame (0x88 | slot) - where the original stream
   had it - and the picture comes out into the surface. A hidden surface the
   client overwrites or destroys is just dropped.
   **iris does not fill queued CAPTURE buffers in queue order** (VP9: 69 of 90
   pictures in another queued buffer than the one queued with their access
   unit). Every queued buffer belongs to a surface whose picture is still
   pending, so the two surfaces trade their dma-bufs (and buffer indices) -
   no copy. MSM_DRV_VIDEO_DEBUG=1 logs queue/output/trades.
   Not done: VP8 (iris on SM8250 lists only H264/HEVC/VP9).
   **HEVC Main done 2026-11-29 11:05** (see "HEVC" above): x265 streams
   (B-pyramid, slices, WPP, weighted, scaling lists, temporal layers, odd
   size, lossless, CTU 16, open GOP, 4K60) and 71 of 74 JCT-VC conformance streams
   (draft_conformance/HEVC_v1 on the ITU wftp: RPS_A-F with SPS sets and
   inter-RPS prediction, RPLM, DSLICE, ENTP, TILES, SLIST, WP, TSCL, RAP,
   NUT, OPFLAG, BUMPING, NoOutPrior, ...) bit-exact; seeks bit-exact; 8
   mid-stream stops, no wedge; 4K decode 101 fps. Two fixes on the way:
   **pic_output_flag 0 / no_output_of_prior_pics_flag 1**: iris then outputs
   no picture (decode order) and the FIFO went out of step, so the header
   rewrite sets/clears them - output is the client's business with VA.
   **Streams of 1-2 pictures** (also H.264) failed: FFmpeg closes the context
   before iris reported the format, and the drain gave up without CAPTURE;
   it now waits for the format first. Not supported (client gets an error):
   long-term pictures in the SPS (LTRPSPS_A: VA has no lt_ref_pic_poc_lsb_sps),
   Main 10 (iris on SM8250 has no 10-bit output format), below 128 px.
   CONFWIN_A differs only by cropping (hwdownload cannot crop left/top; equal
   with -apply_cropping none).
5. Robustness: flush on seek, resolution change, several contexts at once,
   decode errors -> VA_STATUS_ERROR_DECODING_ERROR, iris min buffer counts.
   **2026-11-29:** seek (GoPro -ss 120/300), two processes at once, 720p ->
   1080p change mid-stream: all bit-exact. **iris firmware wedge:** closing a
   decoder with pictures still in the firmware (client stops mid-stream,
   1 in 4 tries) left iris unable to power collapse ("skip power collapse
   ... failed to suspend") and to open any session ("session open failed"
   every 2 s), also for v4l2m2m/Firefox, until `rmmod qcom_iris; modprobe
   qcom_iris` (no reboot needed). Fix in the driver: drain before closing
   (wait for pictures in flight, V4L2_DEC_CMD_STOP, wait for LAST) -> 10/10
   clean. SIGKILL of a plain V4L2 client mid-stream: 0/8 wedged. Kernel
   side not fixed: iris should survive a close with pending work.
   **Clients, 2026-11-29 11:05-11:55:** installed. VLC 3 needs
   vaAcquireBufferHandle on a derived image (added) -> 4K60 HEVC 62 % CPU vs
   200 %. Firefox: the RDD sandbox has no /dev/udmabuf -> surfaces are msm GEM
   buffers (WC) from the render node then (v4l2dec_alloc_dmabuf fallback; test
   with `bwrap --dev-bind / / --bind /dev/null /dev/udmabuf ...`); H.264,
   HEVC, VP9 IsHardwareAccelerated=true, zero copy. Firefox and mpv export
   before they sync -> a picture that later lands in another surface's buffer
   (trade) showed the wrong frame (VP9 colour flicker): ExportSurfaceHandle
   now syncs first. Diagnostics on stderr (no picture in time, failed
   picture, format change, dequeue error); MSM_DRV_VIDEO_DUMP=<prefix> writes
   the access units as sent (IVF/Annex B; not from inside Firefox's sandbox).
   **iris VP9 stall - solved 2026-11-29 13:40.** YouTube "Hozier - Too
   Sweet" (NTpbbQUBbuo, format 313, 4K VP9 ~17 Mbit/s; first 40 s in
   /root/vdec/yt/toosweet-4k.webm, split.ivf = superframes, really-split.ivf =
   hidden frames separate): every few seconds the firmware failed a bitstream
   buffer with HFI_ERR_SESSION_UNSUPPORTED_STREAM (bogus filled_len 1128916)
   and iris marked both queues as failed: instance dead, poll() EPOLLERR, no
   kernel message. Not lone hidden frames (superframes and plain frames hit it
   too), not decode order, not timestamps, not the CAPTURE count, not
   early CAPTURE setup, not the clock (444 MHz floor fails too). The
   firmware's own log (HFI_PROPERTY_SYS_DEBUG_CONFIG, venus layout) shows
   "VenusParseVPNFrmHdr: HW polling reached max iterations" in its two-stage
   VP9 decoder (BSE parses frame N+1 while VPP does N; input N comes back only
   once N+1 is queued) - and with the error log enabled the firmware recovers
   instead of failing the stream: kernel patch 0012 (fw_debug=0x18 default,
   dev_err on unsupported stream, readable "fw:" lines via dynamic debug).
   tests/vdec-order window 2 and 8: 10/10 clean (nearly all failed before);
   VA replays of the clip clean, 960 frames bit-exact, ~140 fps 4K decode.
   Why FFmpeg v4l2m2m never failed is open (timing; deep queues). The driver
   now sends hidden frames with the next frame as a superframe (VP9 annex B),
   as streams carry them; VP9 is on again. tests/vdec-order reads IVF;
   VDEC_NCAP, VDEC_TS_US, VDEC_KICK, VDEC_EARLYCAP for experiments.
6. Install as /usr/lib/dri/msm_drv_video.so (not package-owned), overlay +
   source here, note in NOTIZEN.md.

Build natively on the tablet (gcc, libva headers; meson or a Makefile), source
in this directory, copy to /root/src/vaapi-msm.

## References

- libva: va_backend.h, va.h, va_dec_h264.h / va_dec_hevc.h / va_dec_vp9.h
- Mesa gallium VA frontend (src/gallium/frontends/va): API semantics
- FFmpeg libavcodec/vaapi_decode.c, vaapi_h264.c, vaapi_hevc.c, vaapi_vp9.c:
  what clients send
- libva-v4l2-request (Bootlin, stateless): driver structure
- Linux venus/vdec.c: decode-order control; iris driver in this tree
- Estimate: H.264 working in a few days, all of it 1-2 weeks.
