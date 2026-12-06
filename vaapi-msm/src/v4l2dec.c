// SPDX-License-Identifier: MIT
/*
 * V4L2 stateful decoder (Documentation/userspace-api/media/v4l/
 * dev-decoder.rst) for one VA context. Bitstream (OUTPUT) in MMAP buffers;
 * pictures (CAPTURE) in the client's dma-bufs when their layout is the
 * decoder's, else in MMAP buffers copied out through the output callback.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <linux/udmabuf.h>
#include <linux/videodev2.h>
#include <drm/drm.h>
#include <drm/msm_drm.h>

#include "v4l2dec.h"

#define OUT_TYPE	V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
#define CAP_TYPE	V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
#define DRAIN_INDEX	(V4L2DEC_MAX_CAP - 1)

/*
 * Tags travel as timestamps through the firmware (in microseconds); spaced
 * like 30 fps video so that nothing in there sees an odd stream.
 */
#define TAG_US		33333

static long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void tag_to_tv(uint32_t tag, struct timeval *tv)
{
	uint64_t us = (uint64_t)tag * TAG_US;

	tv->tv_sec = us / 1000000;
	tv->tv_usec = us % 1000000;
}

static uint32_t tv_to_tag(const struct timeval *tv)
{
	uint64_t us = (uint64_t)tv->tv_sec * 1000000 + tv->tv_usec;

	return (us + TAG_US / 2) / TAG_US;
}

static int xioctl(int fd, unsigned long req, void *arg)
{
	int ret;

	do
		ret = ioctl(fd, req, arg);
	while (ret < 0 && errno == EINTR);
	return ret;
}

static int alloc_udmabuf(size_t size, int *memfd)
{
	struct udmabuf_create c = { .flags = UDMABUF_FLAGS_CLOEXEC, .size = size };
	int dev, fd, buf = -1;

	fd = memfd_create("msm_drv_video", MFD_ALLOW_SEALING | MFD_CLOEXEC);
	if (fd < 0)
		return -1;
	dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
	if (dev >= 0 && !ftruncate(fd, size) &&
	    !fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK)) {
		c.memfd = fd;
		buf = xioctl(dev, UDMABUF_CREATE, &c);
	}
	if (dev >= 0)
		close(dev);
	if (buf < 0) {
		close(fd);
		return -1;
	}
	*memfd = fd;
	return buf;
}

/*
 * Without /dev/udmabuf (Firefox's media process may only open the render
 * node): buffer objects of the msm GPU driver, write-combined, so the CPU
 * needs no cache maintenance the GEM dma-bufs would not do.
 */
static int msm_drm = -1;
static pthread_once_t msm_drm_once = PTHREAD_ONCE_INIT;

static void open_msm_drm(void)
{
	unsigned int i;

	for (i = 128; i < 136 && msm_drm < 0; i++) {
		char path[32], name[8] = "";
		struct drm_version v = { .name = name, .name_len = sizeof(name) - 1 };
		int fd;

		snprintf(path, sizeof(path), "/dev/dri/renderD%u", i);
		fd = open(path, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (!xioctl(fd, DRM_IOCTL_VERSION, &v) && !strcmp(name, "msm"))
			msm_drm = fd;
		else
			close(fd);
	}
}

static int alloc_gem(size_t size)
{
	struct drm_msm_gem_new bo = { .size = size, .flags = MSM_BO_WC };
	struct drm_prime_handle prime = { .flags = DRM_CLOEXEC | DRM_RDWR };
	struct drm_gem_close gc = { 0 };

	pthread_once(&msm_drm_once, open_msm_drm);
	if (msm_drm < 0 || xioctl(msm_drm, DRM_IOCTL_MSM_GEM_NEW, &bo))
		return -1;
	prime.handle = gc.handle = bo.handle;
	if (xioctl(msm_drm, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime))
		prime.fd = -1;
	/* the dma-buf keeps the buffer */
	xioctl(msm_drm, DRM_IOCTL_GEM_CLOSE, &gc);
	return prime.fd;
}

int v4l2dec_alloc_dmabuf(size_t size, int *memfd)
{
	int fd = alloc_udmabuf(size, memfd);

	if (fd >= 0)
		return fd;
	*memfd = -1;
	return alloc_gem(size);
}

static int map_mmap(struct v4l2dec *d, int type, unsigned int count)
{
	struct v4l2_requestbuffers rb = { .count = count, .type = type,
					  .memory = V4L2_MEMORY_MMAP };
	unsigned int i, max = type == OUT_TYPE ? V4L2DEC_MAX_OUT : V4L2DEC_MAX_CAP;

	if (xioctl(d->fd, VIDIOC_REQBUFS, &rb))
		return -1;
	if (rb.count > max)
		rb.count = max;
	for (i = 0; i < rb.count; i++) {
		struct v4l2_plane pl[VIDEO_MAX_PLANES] = { 0 };
		struct v4l2_buffer b = { .type = type, .memory = V4L2_MEMORY_MMAP,
					 .index = i, .m.planes = pl,
					 .length = VIDEO_MAX_PLANES };
		void *p;

		if (xioctl(d->fd, VIDIOC_QUERYBUF, &b))
			return -1;
		p = mmap(NULL, pl[0].length, PROT_READ | PROT_WRITE, MAP_SHARED,
			 d->fd, pl[0].m.mem_offset);
		if (p == MAP_FAILED)
			return -1;
		if (type == OUT_TYPE) {
			d->out[i].p = p;
			d->out[i].len = pl[0].length;
			d->out[i].queued = 0;
		} else {
			d->cap[i].p = p;
			d->cap[i].len = pl[0].length;
			d->cap[i].fd = -1;
			d->cap[i].queued = 0;
		}
	}
	if (type == OUT_TYPE)
		d->nout = rb.count;
	else
		d->ncap = rb.count;
	return 0;
}

static void free_cap(struct v4l2dec *d)
{
	struct v4l2_requestbuffers rb = { .type = CAP_TYPE,
		.memory = d->dmabuf ? V4L2_MEMORY_DMABUF : V4L2_MEMORY_MMAP };
	unsigned int i;

	for (i = 0; i < d->ncap; i++)
		if (d->cap[i].p)
			munmap(d->cap[i].p, d->cap[i].len);
	memset(d->cap, 0, sizeof(d->cap));
	d->ncap = 0;
	xioctl(d->fd, VIDIOC_REQBUFS, &rb);
}

static int queue_cap(struct v4l2dec *d, unsigned int i)
{
	struct v4l2_plane pl = { 0 };
	struct v4l2_buffer b = { .type = CAP_TYPE, .index = i,
				 .m.planes = &pl, .length = 1 };

	if (d->dmabuf) {
		b.memory = V4L2_MEMORY_DMABUF;
		pl.m.fd = d->cap[i].fd;
		pl.length = d->sizeimage;
	} else {
		b.memory = V4L2_MEMORY_MMAP;
	}
	if (xioctl(d->fd, VIDIOC_QBUF, &b))
		return -1;
	d->cap[i].queued = 1;
	return 0;
}

/* Client buffer for the next picture (DMABUF mode) */
static int queue_target(struct v4l2dec *d, int fd, unsigned int slot)
{
	if (slot >= V4L2DEC_SLOTS || d->cap[slot].queued)
		return slot >= V4L2DEC_SLOTS ? -1 : 0;
	d->cap[slot].fd = fd;
	return queue_cap(d, slot);
}

/* After a source change event: picture format and buffers */
static int setup_capture(struct v4l2dec *d)
{
	struct v4l2_format f = { .type = CAP_TYPE };
	struct v4l2_selection sel = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
				      .target = V4L2_SEL_TGT_COMPOSE };
	struct v4l2_control mb = { .id = V4L2_CID_MIN_BUFFERS_FOR_CAPTURE };
	int type = CAP_TYPE;
	unsigned int i;

	if (d->cap_streaming) {
		/* resolution change: new buffers for the new size */
		fprintf(stderr, "msm_drv_video: decoder format change in the stream "
			"(%u pictures in flight)\n", d->inflight);
		xioctl(d->fd, VIDIOC_STREAMOFF, &type);
		d->cap_streaming = 0;
		free_cap(d);
	}
	if (xioctl(d->fd, VIDIOC_G_FMT, &f) ||
	    f.fmt.pix_mp.pixelformat != V4L2_PIX_FMT_NV12) {
		fprintf(stderr, "msm_drv_video: decoder picture format is not NV12\n");
		return -1;
	}
	d->stride = f.fmt.pix_mp.plane_fmt[0].bytesperline;
	d->uv_offset = d->stride * f.fmt.pix_mp.height;
	d->sizeimage = f.fmt.pix_mp.plane_fmt[0].sizeimage;
	d->width = f.fmt.pix_mp.width;
	d->height = f.fmt.pix_mp.height;
	if (!xioctl(d->fd, VIDIOC_G_SELECTION, &sel)) {
		d->width = sel.r.width;
		d->height = sel.r.height;
	}

	d->dmabuf = d->layout.stride == d->stride &&
		    d->layout.scanlines == f.fmt.pix_mp.height &&
		    d->layout.size >= d->sizeimage;
	if (d->dmabuf) {
		struct v4l2_requestbuffers rb = { .count = V4L2DEC_MAX_CAP,
						  .type = CAP_TYPE,
						  .memory = V4L2_MEMORY_DMABUF };

		if (xioctl(d->fd, VIDIOC_REQBUFS, &rb) || rb.count < V4L2DEC_MAX_CAP) {
			fprintf(stderr, "msm_drv_video: no DMABUF pictures, copying\n");
			free_cap(d);
			d->dmabuf = 0;
		} else {
			d->ncap = rb.count;
			for (i = 0; i < d->ncap; i++)
				d->cap[i].fd = -1;
		}
	}
	if (!d->dmabuf) {
		if (xioctl(d->fd, VIDIOC_G_CTRL, &mb))
			mb.value = 4;
		if (map_mmap(d, CAP_TYPE, mb.value + 2))
			return -1;
		for (i = 0; i < d->ncap; i++)
			if (queue_cap(d, i))
				return -1;
	}
	if (xioctl(d->fd, VIDIOC_STREAMON, &type))
		return -1;
	d->cap_streaming = 1;
	/* pictures queued before the decoder knew the size */
	for (i = 0; d->dmabuf && i < d->nwaiting; i++)
		if (queue_target(d, d->waiting[i].fd, d->waiting[i].slot))
			return -1;
	d->nwaiting = 0;
	return 0;
}

int v4l2dec_open(struct v4l2dec *d, const char *path, uint32_t pixelformat,
		 unsigned int width, unsigned int height,
		 const struct v4l2dec_layout *layout,
		 v4l2dec_output_fn output, void *opaque)
{
	struct v4l2_ext_control c[2] = {
		{ .id = V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE, .value = 1 },
		{ .id = V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY, .value = 0 },
	};
	struct v4l2_ext_controls cs = { .which = V4L2_CTRL_WHICH_CUR_VAL,
					.count = 2, .controls = c };
	struct v4l2_event_subscription sub = { .type = V4L2_EVENT_SOURCE_CHANGE };
	struct v4l2_format f = { .type = OUT_TYPE };

	memset(d, 0, sizeof(*d));
	d->pixelformat = pixelformat;
	d->output = output;
	d->opaque = opaque;
	if (layout)
		d->layout = *layout;
	d->fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (d->fd < 0)
		return -1;

	/* Decode order (kernel patch 0011): no picture waits for later input */
	if (xioctl(d->fd, VIDIOC_S_EXT_CTRLS, &cs)) {
		fprintf(stderr, "msm_drv_video: decoder without decode order output (%s)\n",
			strerror(errno));
		goto fail;
	}
	f.fmt.pix_mp.pixelformat = pixelformat;
	f.fmt.pix_mp.width = width;
	f.fmt.pix_mp.height = height;
	f.fmt.pix_mp.num_planes = 1;
	f.fmt.pix_mp.plane_fmt[0].sizeimage =
		width * height * 3 / 4 > (1 << 20) ? width * height * 3 / 4 : 1 << 20;
	if (xioctl(d->fd, VIDIOC_S_FMT, &f) ||
	    xioctl(d->fd, VIDIOC_SUBSCRIBE_EVENT, &sub) ||
	    map_mmap(d, OUT_TYPE, 4))
		goto fail;
	return 0;
fail:
	close(d->fd);
	d->fd = -1;
	return -1;
}

/*
 * Drain before stopping: streaming off with pictures still in the firmware
 * (a client closing in the middle of a stream) sometimes left iris unable
 * to power collapse or to open any further session until the module was
 * reloaded. Wait for the pictures in flight, then end the stream as
 * dev-decoder.rst describes (V4L2_DEC_CMD_STOP until the LAST buffer; with
 * client buffers that needs a buffer of our own).
 */
static void drain(struct v4l2dec *d)
{
	struct v4l2_decoder_cmd cmd = { .cmd = V4L2_DEC_CMD_STOP };
	long end = now_ms() + 1000;
	int memfd = -1, fd = -1;

	if (!d->out_streaming)
		return;
	/* a short stream can end before the decoder reported its format */
	while ((d->inflight || !d->cap_streaming) && now_ms() < end)
		if (v4l2dec_poll(d, 20) < 0)
			return;
	if (!d->cap_streaming)
		return;
	if (d->dmabuf) {
		fd = v4l2dec_alloc_dmabuf(d->sizeimage, &memfd);
		d->cap[DRAIN_INDEX].fd = fd;
		if (fd < 0 || queue_cap(d, DRAIN_INDEX))
			goto out;
	}
	if (xioctl(d->fd, VIDIOC_DECODER_CMD, &cmd))
		goto out;
	end = now_ms() + 500;
	while (!d->last_seen && now_ms() < end)
		if (v4l2dec_poll(d, 20) < 0)
			break;
out:
	if (fd >= 0) {
		int type = CAP_TYPE;

		/* not in use by the decoder any more */
		xioctl(d->fd, VIDIOC_STREAMOFF, &type);
		d->cap_streaming = 0;
		close(fd);
		if (memfd >= 0)
			close(memfd);
	}
}

void v4l2dec_close(struct v4l2dec *d)
{
	int type;

	if (d->fd < 0)
		return;
	drain(d);
	type = CAP_TYPE;
	xioctl(d->fd, VIDIOC_STREAMOFF, &type);
	type = OUT_TYPE;
	xioctl(d->fd, VIDIOC_STREAMOFF, &type);
	free_cap(d);
	if (d->nout) {
		struct v4l2_requestbuffers rb = { .type = OUT_TYPE,
						  .memory = V4L2_MEMORY_MMAP };
		unsigned int i;

		for (i = 0; i < d->nout; i++)
			munmap(d->out[i].p, d->out[i].len);
		d->nout = 0;
		xioctl(d->fd, VIDIOC_REQBUFS, &rb);
	}
	close(d->fd);
	d->fd = -1;
}

static int dequeue_out(struct v4l2dec *d)
{
	struct v4l2_plane pl = { 0 };
	struct v4l2_buffer b = { .type = OUT_TYPE, .memory = V4L2_MEMORY_MMAP,
				 .m.planes = &pl, .length = 1 };

	while (!xioctl(d->fd, VIDIOC_DQBUF, &b))
		if (b.index < d->nout)
			d->out[b.index].queued = 0;
	return errno == EAGAIN || errno == EPIPE ? 0 : -1;
}

static int dequeue_cap(struct v4l2dec *d)
{
	int n = 0;

	for (;;) {
		struct v4l2_plane pl = { 0 };
		struct v4l2_buffer b = { .type = CAP_TYPE,
			.memory = d->dmabuf ? V4L2_MEMORY_DMABUF : V4L2_MEMORY_MMAP,
			.m.planes = &pl, .length = 1 };

		if (xioctl(d->fd, VIDIOC_DQBUF, &b)) {
			if (errno == EAGAIN || errno == EPIPE)
				return n;
			fprintf(stderr, "msm_drv_video: picture dequeue failed: %s\n",
				strerror(errno));
			return -1;
		}
		if (b.index >= d->ncap)
			continue;
		d->cap[b.index].queued = 0;
		if (b.flags & V4L2_BUF_FLAG_LAST)
			d->last_seen = 1;
		if ((b.flags & V4L2_BUF_FLAG_ERROR) || pl.bytesused)
			if (d->inflight)
				d->inflight--;
		if (b.flags & V4L2_BUF_FLAG_ERROR) {
			/* iris drops payload and timestamp of a failed picture */
			struct v4l2dec_picture pic = { .error = 1, .slot = -1 };

			d->output(d->opaque, &pic);
			n++;
		} else if (pl.bytesused) {
			struct v4l2dec_picture pic = {
				.tag = tv_to_tag(&b.timestamp),
				.slot = d->dmabuf ? (int)b.index : -1,
				.data = d->dmabuf ? NULL : d->cap[b.index].p,
				.stride = d->stride, .uv_offset = d->uv_offset,
				.width = d->width, .height = d->height,
			};

			d->output(d->opaque, &pic);
			n++;
		}
		/* client buffers come back with their next picture */
		if (d->last_seen || d->dmabuf)
			continue;
		if (queue_cap(d, b.index))
			return -1;
	}
}

static int handle_events(struct v4l2dec *d)
{
	struct v4l2_event ev;

	while (!xioctl(d->fd, VIDIOC_DQEVENT, &ev))
		if (ev.type == V4L2_EVENT_SOURCE_CHANGE &&
		    (ev.u.src_change.changes & V4L2_EVENT_SRC_CH_RESOLUTION) &&
		    setup_capture(d))
			return -1;
	return 0;
}

int v4l2dec_poll(struct v4l2dec *d, int timeout_ms)
{
	long end = now_ms() + timeout_ms;
	int out = 0;

	do {
		struct pollfd p = { .fd = d->fd,
				    .events = POLLIN | POLLOUT | POLLPRI };
		long left = end - now_ms();
		int n;

		if (poll(&p, 1, left > 0 ? left : 0) < 0 && errno != EINTR)
			return -1;
		if ((p.revents & POLLPRI) && handle_events(d))
			return -1;
		if ((p.revents & POLLOUT) && dequeue_out(d))
			return -1;
		if ((p.revents & POLLIN) && d->cap_streaming) {
			n = dequeue_cap(d);
			if (n < 0)
				return -1;
			out += n;
		}
		if (out)
			break;
		/* POLLERR while nothing is queued yet: nothing to wait for */
		if ((p.revents & POLLERR) && !(p.revents & (POLLIN | POLLOUT | POLLPRI)))
			usleep(1000);
	} while (now_ms() < end);
	return out;
}

int v4l2dec_decode(struct v4l2dec *d, const uint8_t *data, size_t len,
		   uint32_t tag, int target_fd, unsigned int slot)
{
	long end = now_ms() + 2000;
	unsigned int i;

	for (;;) {
		for (i = 0; i < d->nout; i++)
			if (!d->out[i].queued)
				break;
		if (i < d->nout)
			break;
		if (now_ms() > end || v4l2dec_poll(d, 20) < 0)
			return -1;
	}
	if (len > d->out[i].len) {
		fprintf(stderr, "msm_drv_video: access unit of %zu bytes > %zu\n",
			len, d->out[i].len);
		return -1;
	}

	/* its picture buffer first: in decode order it takes the next one */
	if (target_fd >= 0) {
		if (d->cap_streaming) {
			if (d->dmabuf && queue_target(d, target_fd, slot))
				return -1;
		} else if (d->nwaiting < V4L2DEC_SLOTS) {
			d->waiting[d->nwaiting].fd = target_fd;
			d->waiting[d->nwaiting].slot = slot;
			d->nwaiting++;
		}
	}

	struct v4l2_plane pl = { .bytesused = len };
	struct v4l2_buffer b = { .type = OUT_TYPE, .memory = V4L2_MEMORY_MMAP,
				 .index = i, .m.planes = &pl, .length = 1 };

	memcpy(d->out[i].p, data, len);
	tag_to_tv(tag, &b.timestamp);
	if (xioctl(d->fd, VIDIOC_QBUF, &b))
		return -1;
	d->out[i].queued = 1;
	if (tag)			/* tag 0: no picture comes out */
		d->inflight++;
	if (!d->out_streaming) {
		int type = OUT_TYPE;

		if (xioctl(d->fd, VIDIOC_STREAMON, &type))
			return -1;
		d->out_streaming = 1;
	}
	return 0;
}
