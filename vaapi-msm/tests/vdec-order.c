// SPDX-License-Identifier: GPL-2.0
/*
 * Tab S7+ iris decoder: output order test (VA-API plan, phase 0).
 *
 *   vdec-order <decoder node> <annex-b .h264 | VP9 .ivf> <0|1> [hash file]
 *
 * Feeds the stream one access unit per OUTPUT buffer, the timestamp being
 * the decode index + 1, with V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE set
 * to the third argument (and DISPLAY_DELAY 0). Prints the CAPTURE timestamps:
 * in decode order they rise monotonically, in display order B-frames make
 * them go back. The hash file gets "timestamp hash" of each picture's visible
 * luma, so both modes can be checked to give the same picture per input.
 * VDEC_WINDOW=n limits the access units in flight (default 8): with 1 the
 * next one is only queued after the picture of the last one came out, as a
 * VA-API client that syncs every surface right after vaEndPicture (VP9
 * frames without a picture do not count). VDEC_NCAP=n: picture buffers
 * (default min + 4); VDEC_TS_US=n: timestamp spacing (default 1 us);
 * VDEC_KICK=1: allow one more access unit after 300 ms without a picture.
 * An .ivf (VP9) is fed one IVF frame per buffer: superframes stay whole
 * unless split beforehand.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <linux/videodev2.h>

#define NOUT	8
#define MAXCAP	32
#define MAXAU	20000

static int fd;
static long ts_us = 1;
static int ivf;		/* VDEC_TS_US: timestamp spacing */
static uint8_t *bs;
static size_t bslen;
static struct { size_t off, len; } aus[MAXAU];
static int naus;

static struct { void *p; size_t len; } outb[NOUT], capb[MAXCAP];
static int ncap, cap_on;
static int free_out[NOUT], nfree;
static unsigned int width, height, stride;

static void die(const char *what)
{
	perror(what);
	exit(1);
}

static int xioctl(unsigned long req, void *arg)
{
	int ret;

	do
		ret = ioctl(fd, req, arg);
	while (ret < 0 && errno == EINTR);
	return ret;
}

/*
 * Annex B -> access units: a new one starts at an AUD/SEI/SPS/PPS after a
 * slice, or at a slice with first_mb_in_slice == 0 (ue(v) 0 = a leading 1
 * bit) after a slice.
 */
static void split(void)
{
	size_t i = 0, start = 0;
	int seen_slice = 0;

	while (i + 4 < bslen) {
		if (bs[i] || bs[i + 1] || bs[i + 2] != 1) {
			i++;
			continue;
		}
		size_t sc = (i > 0 && !bs[i - 1]) ? i - 1 : i;
		int type = bs[i + 3] & 0x1f;
		int slice = type == 1 || type == 5;
		int newau = seen_slice &&
			((type >= 6 && type <= 9) || (slice && (bs[i + 4] & 0x80)));

		if (newau && naus < MAXAU - 1) {
			aus[naus].off = start;
			aus[naus].len = sc - start;
			naus++;
			start = sc;
			seen_slice = 0;
		}
		if (slice)
			seen_slice = 1;
		i += 3;
	}
	aus[naus].off = start;
	aus[naus].len = bslen - start;
	naus++;
}

/* IVF (VP9, one frame per packet, e.g. after vp9_superframe_split) */
static int split_ivf(void)
{
	size_t pos = 32;

	if (bslen < 32 || memcmp(bs, "DKIF", 4))
		return 0;
	width = bs[12] | bs[13] << 8;
	height = bs[14] | bs[15] << 8;
	while (pos + 12 <= bslen && naus < MAXAU) {
		size_t n = bs[pos] | bs[pos + 1] << 8 | bs[pos + 2] << 16 |
			   (size_t)bs[pos + 3] << 24;

		if (pos + 12 + n > bslen)
			break;
		aus[naus].off = pos + 12;
		aus[naus].len = n;
		naus++;
		pos += 12 + n;
	}
	return 1;
}

/* VP9 profile 0 frame with show_frame 0: no picture comes out for it */
static int au_hidden(int a)
{
	uint8_t b = bs[aus[a].off];

	return ivf && (b & 0xf0) == 0x80 && !(b & 0x08) && !(b & 0x02);
}

static void reqbufs(int type, int count, int *got)
{
	struct v4l2_requestbuffers rb = { .count = count, .type = type,
					  .memory = V4L2_MEMORY_MMAP };

	if (xioctl(VIDIOC_REQBUFS, &rb))
		die("REQBUFS");
	*got = rb.count;
}

static void map(int type, int i, void **p, size_t *len)
{
	struct v4l2_plane pl[VIDEO_MAX_PLANES] = { 0 };
	struct v4l2_buffer b = { .type = type, .memory = V4L2_MEMORY_MMAP,
				 .index = i, .m.planes = pl,
				 .length = VIDEO_MAX_PLANES };

	if (xioctl(VIDIOC_QUERYBUF, &b))
		die("QUERYBUF");
	*len = pl[0].length;
	*p = mmap(NULL, *len, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		  pl[0].m.mem_offset);
	if (*p == MAP_FAILED)
		die("mmap");
}

static void queue_out(int i, int a)
{
	struct v4l2_plane pl = { 0 };
	struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
				 .memory = V4L2_MEMORY_MMAP, .index = i,
				 .m.planes = &pl, .length = 1 };

	if (aus[a].len > outb[i].len) {
		fprintf(stderr, "access unit %d too big (%zu)\n", a, aus[a].len);
		exit(1);
	}
	memcpy(outb[i].p, bs + aus[a].off, aus[a].len);
	pl.bytesused = aus[a].len;
	b.timestamp.tv_sec = (a + 1) * ts_us / 1000000;
	b.timestamp.tv_usec = (a + 1) * ts_us % 1000000;
	if (xioctl(VIDIOC_QBUF, &b))
		die("QBUF output");
}

static void queue_cap(int i)
{
	struct v4l2_plane pl = { 0 };
	struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE,
				 .memory = V4L2_MEMORY_MMAP, .index = i,
				 .m.planes = &pl, .length = 1 };

	if (xioctl(VIDIOC_QBUF, &b))
		die("QBUF capture");
}

static void setup_capture(void)
{
	struct v4l2_format f = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE };
	struct v4l2_selection sel = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
				      .target = V4L2_SEL_TGT_COMPOSE };
	struct v4l2_control mb = { .id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE };
	int type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, i;

	if (xioctl(VIDIOC_G_FMT, &f))
		die("G_FMT capture");
	/* early (VDEC_EARLYCAP): set it, as FFmpeg does, so the sizes agree */
	if (!cap_on && getenv("VDEC_EARLYCAP") && xioctl(VIDIOC_S_FMT, &f))
		die("S_FMT capture");
	stride = f.fmt.pix_mp.plane_fmt[0].bytesperline;
	width = f.fmt.pix_mp.width;
	height = f.fmt.pix_mp.height;
	if (!xioctl(VIDIOC_G_SELECTION, &sel)) {
		width = sel.r.width;
		height = sel.r.height;
	}
	if (xioctl(VIDIOC_G_CTRL, &mb))
		mb.value = 4;
	/* VDEC_NCAP=n: that many picture buffers instead of min + 4 */
	i = getenv("VDEC_NCAP") ? atoi(getenv("VDEC_NCAP")) : mb.value + 4;
	reqbufs(type, i > MAXCAP ? MAXCAP : i, &ncap);
	for (i = 0; i < ncap; i++) {
		map(type, i, &capb[i].p, &capb[i].len);
		queue_cap(i);
	}
	if (xioctl(VIDIOC_STREAMON, &type))
		die("STREAMON capture");
	cap_on = 1;
	printf("capture %ux%u stride %u, %d buffers (min %d)\n",
	       width, height, stride, ncap, mb.value);
}

static uint64_t hash_luma(const uint8_t *p)
{
	uint64_t h = 1469598103934665603ULL;
	unsigned int x, y;

	for (y = 0; y < height; y++)
		for (x = 0; x < width; x++)
			h = (h ^ p[y * stride + x]) * 1099511628211ULL;
	return h;
}

int main(int argc, char **argv)
{
	int type_out = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
	int order, nout, next = 0, inflight = 0, stop_sent = 0, done = 0;
	int frames = 0, back = 0, last = 0, i, window = NOUT;
	FILE *hf = NULL;
	struct timespec t0, t, tlast;

	if (argc < 4) {
		fprintf(stderr, "usage: %s <dev> <file.h264> <0|1> [hashes]\n",
			argv[0]);
		return 2;
	}
	order = atoi(argv[3]);
	if (getenv("VDEC_TS_US"))
		ts_us = atol(getenv("VDEC_TS_US"));
	if (getenv("VDEC_WINDOW"))
		window = atoi(getenv("VDEC_WINDOW"));
	if (argc > 4 && !(hf = fopen(argv[4], "w")))
		die(argv[4]);

	int bf = open(argv[2], O_RDONLY);

	if (bf < 0)
		die(argv[2]);
	bslen = lseek(bf, 0, SEEK_END);
	bs = mmap(NULL, bslen, PROT_READ, MAP_PRIVATE, bf, 0);
	if (bs == MAP_FAILED)
		die("mmap stream");
	ivf = split_ivf();

	if (!ivf)
		split();
	printf("%d access units\n", naus);

	fd = open(argv[1], O_RDWR | O_NONBLOCK);
	if (fd < 0)
		die(argv[1]);

	struct v4l2_ext_control c[2] = {
		{ .id = V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE, .value = order },
		{ .id = V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY, .value = 0 },
	};
	struct v4l2_ext_controls cs = { .which = V4L2_CTRL_WHICH_CUR_VAL,
					.count = 2, .controls = c };

	/* Display order needs no control (and the old driver has none) */
	if (xioctl(VIDIOC_S_EXT_CTRLS, &cs) && order)
		die("S_EXT_CTRLS display delay");

	struct v4l2_format f = { .type = type_out };

	f.fmt.pix_mp.pixelformat = ivf ? V4L2_PIX_FMT_VP9 : V4L2_PIX_FMT_H264;
	f.fmt.pix_mp.width = ivf ? width : 1920;
	f.fmt.pix_mp.height = ivf ? height : 1080;
	f.fmt.pix_mp.num_planes = 1;
	f.fmt.pix_mp.plane_fmt[0].sizeimage = ivf ? 8 << 20 : 2 << 20;
	if (xioctl(VIDIOC_S_FMT, &f))
		die("S_FMT output");

	struct v4l2_event_subscription sub = { .type = V4L2_EVENT_SOURCE_CHANGE };

	if (xioctl(VIDIOC_SUBSCRIBE_EVENT, &sub))
		die("SUBSCRIBE source change");
	sub.type = V4L2_EVENT_EOS;
	xioctl(VIDIOC_SUBSCRIBE_EVENT, &sub);

	reqbufs(type_out, NOUT, &nout);
	for (i = 0; i < nout; i++) {
		map(type_out, i, &outb[i].p, &outb[i].len);
		if (next < naus && inflight < window) {
			inflight += !au_hidden(next);
			queue_out(i, next++);
		} else {
			free_out[nfree++] = i;
		}
	}
	if (xioctl(VIDIOC_STREAMON, &type_out))
		die("STREAMON output");
	/* VDEC_EARLYCAP=1: picture buffers before the format event, as FFmpeg */
	if (getenv("VDEC_EARLYCAP"))
		setup_capture();

	clock_gettime(CLOCK_MONOTONIC, &t0);
	tlast = t0;
	printf("timestamps:");
	while (!done) {
		struct pollfd p = { .fd = fd, .events = POLLIN | POLLOUT | POLLPRI };

		clock_gettime(CLOCK_MONOTONIC, &t);
		if (t.tv_sec - t0.tv_sec > 30) {
			fprintf(stderr, "\ntimeout\n");
			break;
		}
		while (nfree && next < naus && inflight < window) {
			inflight += !au_hidden(next);
			queue_out(free_out[--nfree], next++);
		}
		int pr = poll(&p, 1, getenv("VDEC_KICK") ? 100 : 1000);

		/* VDEC_KICK: no picture for 300 ms - give it more input */
		if (getenv("VDEC_KICK") && inflight && next < naus) {
			clock_gettime(CLOCK_MONOTONIC, &t);
			if ((t.tv_sec - tlast.tv_sec) * 1000 +
			    (t.tv_nsec - tlast.tv_nsec) / 1000000 > 300) {
				printf(" [kick at %d revents %#x]", next, pr > 0 ? p.revents : 0);
				window++;
				tlast = t;
			}
		}
		if (pr <= 0)
			continue;
		if (p.revents & POLLPRI) {
			struct v4l2_event ev;

			while (!xioctl(VIDIOC_DQEVENT, &ev))
				if (ev.type == V4L2_EVENT_SOURCE_CHANGE && !cap_on)
					setup_capture();
		}
		if (p.revents & POLLERR) {
			usleep(10000);
			continue;
		}
		if (p.revents & POLLOUT) {
			struct v4l2_plane pl = { 0 };
			struct v4l2_buffer b = { .type = type_out,
						 .memory = V4L2_MEMORY_MMAP,
						 .m.planes = &pl, .length = 1 };

			while (!xioctl(VIDIOC_DQBUF, &b)) {
				free_out[nfree++] = b.index;
				if (window >= NOUT)
					inflight--;
			}
			if (next == naus && nfree == nout && !stop_sent) {
				struct v4l2_decoder_cmd cmd = { .cmd = V4L2_DEC_CMD_STOP };

				if (xioctl(VIDIOC_DECODER_CMD, &cmd))
					die("DECODER_CMD stop");
				stop_sent = 1;
			}
		}
		if ((p.revents & POLLIN) && cap_on) {
			struct v4l2_plane pl = { 0 };
			struct v4l2_buffer b = {
				.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE,
				.memory = V4L2_MEMORY_MMAP,
				.m.planes = &pl, .length = 1 };

			while (!xioctl(VIDIOC_DQBUF, &b)) {
				if (pl.bytesused) {
					clock_gettime(CLOCK_MONOTONIC, &tlast);
					int ts = (b.timestamp.tv_sec * 1000000L +
						  b.timestamp.tv_usec) / ts_us;

					if (window < NOUT && inflight)
						inflight--;
					if (frames < 48)
						printf(" %d", ts);
					if (ts < last)
						back++;
					last = ts;
					frames++;
					if (hf)
						fprintf(hf, "%d %016llx\n", ts,
							(unsigned long long)hash_luma(capb[b.index].p));
				}
				if (b.flags & V4L2_BUF_FLAG_LAST) {
					done = 1;
					break;
				}
				queue_cap(b.index);
			}
		}
	}
	printf("%s\n%d pictures from %d access units, %d steps back -> %s order\n",
	       frames > 48 ? " ..." : "", frames, naus, back,
	       back ? "display" : "decode");
	if (hf)
		fclose(hf);
	return done && frames ? 0 : 1;
}
