/* SPDX-License-Identifier: MIT */
/*
 * One V4L2 stateful decoder instance (iris), in decode order: every picture
 * comes out right after its access unit, tagged with the tag it was queued
 * with.
 *
 * Pictures go either straight into the client's dma-bufs (CAPTURE DMABUF,
 * one buffer index per client buffer, queued with its access unit), or,
 * when those do not have the decoder's layout, into the decoder's own
 * buffers to be copied out.
 */
#ifndef MSM_V4L2DEC_H
#define MSM_V4L2DEC_H

#include <stddef.h>
#include <stdint.h>

#define V4L2DEC_MAX_OUT		8
#define V4L2DEC_MAX_CAP		32
/* slots for client dma-bufs; the last index is for draining */
#define V4L2DEC_SLOTS		(V4L2DEC_MAX_CAP - 1)

struct v4l2dec_picture {
	uint32_t tag;			/* as queued */
	int error;			/* failed picture: no tag, no data */
	int slot;			/* client dma-buf it is in, or -1 */
	const uint8_t *data;		/* else NV12: Y, then UV at uv_offset */
	unsigned int stride, uv_offset;
	unsigned int width, height;	/* visible */
};

/* Called for every decoded picture; the data is valid during the call */
typedef void (*v4l2dec_output_fn)(void *opaque, const struct v4l2dec_picture *pic);

/* NV12 layout of the client's dma-bufs */
struct v4l2dec_layout {
	unsigned int stride, scanlines;	/* luma; chroma follows */
	size_t size;
};

struct v4l2dec {
	int fd;
	uint32_t pixelformat;
	v4l2dec_output_fn output;
	void *opaque;
	struct v4l2dec_layout layout;	/* stride 0: copy only */

	int out_streaming, cap_streaming;
	int dmabuf;			/* CAPTURE takes the client's dma-bufs */
	unsigned int inflight;		/* access units without their picture */
	int last_seen;			/* drained: LAST buffer dequeued */
	unsigned int nout, ncap;
	struct { void *p; size_t len; int queued; } out[V4L2DEC_MAX_OUT];
	struct { void *p; size_t len; int fd, queued; } cap[V4L2DEC_MAX_CAP];
	struct { int fd; unsigned int slot; } waiting[V4L2DEC_SLOTS];
	unsigned int nwaiting;		/* targets before CAPTURE was set up */
	unsigned int stride, uv_offset, width, height;
	size_t sizeimage;
};

int v4l2dec_open(struct v4l2dec *d, const char *path, uint32_t pixelformat,
		 unsigned int width, unsigned int height,
		 const struct v4l2dec_layout *layout,
		 v4l2dec_output_fn output, void *opaque);
void v4l2dec_close(struct v4l2dec *d);

/*
 * Queues one access unit; may wait for a free buffer. target_fd/slot: the
 * client dma-buf for its picture (-1: none). Tag 0: no picture comes out
 * (a VP9 frame that is not shown).
 */
int v4l2dec_decode(struct v4l2dec *d, const uint8_t *data, size_t len,
		   uint32_t tag, int target_fd, unsigned int slot);

/*
 * Handles events and finished buffers for up to timeout_ms (0: what is
 * there); returns the number of pictures output, or -1 on an error.
 */
int v4l2dec_poll(struct v4l2dec *d, int timeout_ms);

/*
 * dma-buf of size bytes, CPU-mappable: backed by a memfd (udmabuf, *memfd
 * set; map that, cached) or else an msm GEM buffer (*memfd -1; map the
 * dma-buf, write-combined). -1 if neither is possible.
 */
int v4l2dec_alloc_dmabuf(size_t size, int *memfd);

#endif
