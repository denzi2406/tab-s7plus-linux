// SPDX-License-Identifier: MIT
/*
 * msm_drv_video: VA-API driver for the Qualcomm iris video decoder (SM8250,
 * Galaxy Tab S7+), on top of its V4L2 stateful mem2mem interface. See
 * ../PLAN.md.
 *
 * H.264: every picture is turned back into an access unit (rebuilt SPS/PPS +
 * the client's slice NAL units). HEVC: the same with rebuilt VPS/SPS/PPS and
 * the slice headers rewritten for them (explicit short-term RPS). VP9: the
 * client's slice data is the whole frame and goes to the decoder as it is. Decoding is in decode order, so a
 * picture is in its surface as soon as the decoder is done with it.
 *
 * Surfaces are memfd-backed dma-bufs (udmabuf) in the decoder's NV12 layout:
 * the decoder writes into them directly, the CPU maps them cached, and they
 * export as DRM PRIME for zero-copy display. Without udmabuf (sandboxed
 * clients) they are msm GEM buffers instead, write-combined; without either,
 * plain memory, and pictures are copied in.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <linux/dma-buf.h>
#include <linux/videodev2.h>

#include <va/va.h>
#include <va/va_backend.h>
#include <va/va_drmcommon.h>
#include <va/va_dec_hevc.h>
#include <va/va_dec_vp9.h>

#include "h264.h"
#include "hevc.h"
#include "v4l2dec.h"

#define MSM_VENDOR	"msm_drv_video (iris V4L2 bridge, phase 4)"

/* Decoder limits when the driver does not report them */
#define MIN_SIZE	128
#define MAX_SIZE	4096

#define SYNC_TIMEOUT_MS	3000

static int debug;
#define DBG(...)	do { if (debug) fprintf(stderr, "msm_drv_video: " __VA_ARGS__); } while (0)
#define MAX_PENDING	64

#define ALIGN(x, a)	(((x) + (a) - 1) & ~((a) - 1))

#define FOURCC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | \
			    (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
#define DRM_NV12	FOURCC('N', 'V', '1', '2')
#define DRM_R8		FOURCC('R', '8', ' ', ' ')
#define DRM_GR88	FOURCC('G', 'R', '8', '8')
#define DRM_MOD_LINEAR	0

enum obj_type { OBJ_CONFIG, OBJ_CONTEXT, OBJ_SURFACE, OBJ_BUFFER, OBJ_IMAGE,
		OBJ_TYPES };

struct obj_table {
	void **p;
	unsigned int n;
};

struct msm_config {
	VAProfile profile;
	VAEntrypoint entrypoint;
	unsigned int rt_format;
};

struct msm_context;

struct msm_surface {
	unsigned int width, height;
	unsigned int pitch, scanlines, uv_offset;	/* iris NV12 layout */
	size_t size;
	uint8_t *data;			/* NV12, CPU mapping */
	int memfd, dmabuf;		/* -1: plain memory */
	struct msm_context *ctx;	/* decoding into it */
	int pending, error;
	struct msm_context *slot_ctx;	/* decoder buffer index it has there */
	unsigned int slot;
	VASurfaceID id;
	int hidden;			/* VP9 frame not shown (yet): pending */
};

struct msm_buffer {
	VABufferType type;
	unsigned int size, num_elements;
	uint8_t *data;
	int external;			/* surface memory (derived image) */
	int sync_fd;			/* its dma-buf for CPU access, or -1 */
	int handle_fd;			/* vaAcquireBufferHandle(), or -1 */
};

struct msm_image {
	VAImage image;
};

struct msm_pps {
	unsigned int l0, l1;		/* num_ref_idx_lX_default_active_minus1 */
	uint8_t nal[NAL_MAX];		/* as last sent */
	size_t len;
};

struct msm_driver;

struct msm_context {
	struct msm_driver *drv;
	VAProfile profile;
	int vp9, hevc;
	VAPictureParameterBufferHEVC hevcpic;
	VAIQMatrixBufferHEVC hevciq;
	struct { uint32_t offset, size; } *hevcslices;	/* waiting for their data */
	size_t nhevcslices, hevcslices_cap;
	VADecPictureParameterBufferVP9 vp9pic;
	struct { uint32_t offset, size; } vp9slices[8];
	unsigned int nvp9slices;
	VASurfaceID vp9_slot[8];	/* reference slots, as the decoder has them */
	uint8_t *vp9_stash;		/* hidden frames for the next superframe */
	size_t vp9_stash_len, vp9_stash_cap;
	uint32_t vp9_stash_size[7];
	unsigned int vp9_nstash;
	unsigned int width, height;
	struct v4l2dec dec;
	int dec_open;

	/* the picture being rendered */
	VASurfaceID target;
	int have_pic, have_iq;
	VAPictureParameterBufferH264 pic;
	VAIQMatrixBufferH264 iq;
	VASliceParameterBufferH264 *slices;	/* waiting for their data */
	unsigned int nslices, slices_cap;
	unsigned int slices_done, pps_id;
	uint8_t *bs;				/* slice NAL units */
	size_t bs_len, bs_cap;

	/* what the decoder got so far */
	uint8_t sps[NAL_MAX];		/* H.264 SPS, HEVC VPS + SPS */
	size_t sps_len;
	struct msm_pps *pps[256];
	uint8_t *au;
	size_t au_cap;

	/* pictures queued, in decode order = output order */
	uint32_t seq;
	struct { uint32_t tag; VASurfaceID surface; } fifo[MAX_PENDING];
	unsigned int fifo_head, fifo_count;

	/* decoder buffer index of each surface (DMABUF pictures) */
	VASurfaceID slot_surface[V4L2DEC_SLOTS];
	unsigned int slot_next;
	int copy_warned;
	FILE *dump;			/* MSM_DRV_VIDEO_DUMP */
	unsigned int ndumped;
};

struct msm_driver {
	pthread_mutex_t lock;
	char dec_path[280];		/* V4L2 decoder node */
	int has_h264, has_hevc, has_vp9;
	int dmabuf_surfaces;		/* udmabuf or msm GEM */
	unsigned int max_width, max_height;
	struct obj_table obj[OBJ_TYPES];
};

static const VAProfile h264_profiles[] = {
	VAProfileH264ConstrainedBaseline,
	VAProfileH264Main,
	VAProfileH264High,
};

#define N_H264		(sizeof(h264_profiles) / sizeof(h264_profiles[0]))
#define N_PROFILES	(N_H264 + 2)

static struct msm_driver *drv(VADriverContextP ctx)
{
	return ctx->pDriverData;
}

/* Object IDs: type in the top byte, table index + 1 below */
static unsigned int obj_add(struct msm_driver *d, enum obj_type t, void *o)
{
	struct obj_table *tb = &d->obj[t];
	unsigned int i;
	void **p;

	for (i = 0; i < tb->n; i++)
		if (!tb->p[i])
			break;
	if (i == tb->n) {
		if (tb->n >= 0xffff)
			return 0;
		p = realloc(tb->p, (tb->n + 64) * sizeof(*p));
		if (!p)
			return 0;
		memset(p + tb->n, 0, 64 * sizeof(*p));
		tb->p = p;
		tb->n += 64;
	}
	tb->p[i] = o;
	return (t + 1) << 24 | (i + 1);
}

static void *obj_get(struct msm_driver *d, enum obj_type t, unsigned int id)
{
	unsigned int i = (id & 0xffffff) - 1;

	if (id >> 24 != (unsigned int)t + 1 || i >= d->obj[t].n)
		return NULL;
	return d->obj[t].p[i];
}

static void obj_del(struct msm_driver *d, enum obj_type t, unsigned int id)
{
	if (obj_get(d, t, id))
		d->obj[t].p[(id & 0xffffff) - 1] = NULL;
}

static int xioctl(int fd, unsigned long req, void *arg)
{
	int ret;

	do
		ret = ioctl(fd, req, arg);
	while (ret < 0 && errno == EINTR);
	return ret;
}

/*
 * The decoder node is the iris M2M device whose OUTPUT (bitstream) queue
 * takes H.264; the encoder takes raw formats there. Node numbers change
 * between boots.
 */
static int find_decoder(struct msm_driver *d)
{
	struct dirent *de;
	DIR *dir = opendir("/dev");

	if (!dir)
		return -1;
	while ((de = readdir(dir))) {
		struct v4l2_capability cap = { 0 };
		struct v4l2_fmtdesc fmt = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE };
		char path[sizeof(d->dec_path)];
		int fd, h264 = 0;

		if (strncmp(de->d_name, "video", 5))
			continue;
		if (snprintf(path, sizeof(path), "/dev/%s", de->d_name) >=
		    (int)sizeof(path))
			continue;
		fd = open(path, O_RDWR | O_NONBLOCK);
		if (fd < 0)
			continue;
		if (xioctl(fd, VIDIOC_QUERYCAP, &cap) ||
		    strcmp((char *)cap.driver, "iris_driver") ||
		    !(cap.device_caps & V4L2_CAP_VIDEO_M2M_MPLANE)) {
			close(fd);
			continue;
		}
		for (fmt.index = 0; !xioctl(fd, VIDIOC_ENUM_FMT, &fmt); fmt.index++) {
			if (fmt.pixelformat == V4L2_PIX_FMT_H264)
				h264 = 1;
			if (fmt.pixelformat == V4L2_PIX_FMT_HEVC)
				d->has_hevc = 1;
			if (fmt.pixelformat == V4L2_PIX_FMT_VP9)
				d->has_vp9 = 1;
		}
		if (h264) {
			struct v4l2_frmsizeenum fs = {
				.pixel_format = V4L2_PIX_FMT_H264 };

			d->has_h264 = 1;
			d->max_width = MAX_SIZE;
			d->max_height = MAX_SIZE;
			if (!xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs) &&
			    fs.type != V4L2_FRMSIZE_TYPE_DISCRETE) {
				d->max_width = fs.stepwise.max_width;
				d->max_height = fs.stepwise.max_height;
			}
			strcpy(d->dec_path, path);
			close(fd);
			break;
		}
		close(fd);
	}
	closedir(dir);
	return d->has_h264 ? 0 : -1;
}

static int profile_supported(struct msm_driver *d, VAProfile profile)
{
	unsigned int i;

	for (i = 0; d->has_h264 && i < N_H264; i++)
		if (h264_profiles[i] == profile)
			return 1;
	if (profile == VAProfileHEVCMain)
		return d->has_hevc;
	return d->has_vp9 && profile == VAProfileVP9Profile0;
}

static long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

#define LOCKED(ctx)	struct msm_driver *d = drv(ctx); \
			pthread_mutex_lock(&d->lock)
#define RETURN(v)	do { VAStatus r_ = (v); \
			pthread_mutex_unlock(&d->lock); return r_; } while (0)

/* Configs */

static VAStatus msm_QueryConfigProfiles(VADriverContextP ctx,
					VAProfile *profile_list,
					int *num_profiles)
{
	struct msm_driver *d = drv(ctx);
	unsigned int i;

	*num_profiles = 0;
	for (i = 0; d->has_h264 && i < N_H264; i++)
		profile_list[(*num_profiles)++] = h264_profiles[i];
	if (d->has_hevc)
		profile_list[(*num_profiles)++] = VAProfileHEVCMain;
	if (d->has_vp9)
		profile_list[(*num_profiles)++] = VAProfileVP9Profile0;
	return VA_STATUS_SUCCESS;
}

static VAStatus msm_QueryConfigEntrypoints(VADriverContextP ctx,
					   VAProfile profile,
					   VAEntrypoint *entrypoint_list,
					   int *num_entrypoints)
{
	if (!profile_supported(drv(ctx), profile))
		return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
	entrypoint_list[0] = VAEntrypointVLD;
	*num_entrypoints = 1;
	return VA_STATUS_SUCCESS;
}

static VAStatus msm_GetConfigAttributes(VADriverContextP ctx,
					VAProfile profile,
					VAEntrypoint entrypoint,
					VAConfigAttrib *attrib_list,
					int num_attribs)
{
	struct msm_driver *d = drv(ctx);
	int i;

	if (!profile_supported(d, profile))
		return VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
	if (entrypoint != VAEntrypointVLD)
		return VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;

	for (i = 0; i < num_attribs; i++) {
		switch (attrib_list[i].type) {
		case VAConfigAttribRTFormat:
			attrib_list[i].value = VA_RT_FORMAT_YUV420;
			break;
		case VAConfigAttribDecSliceMode:
			attrib_list[i].value = VA_DEC_SLICE_MODE_NORMAL;
			break;
		case VAConfigAttribMaxPictureWidth:
			attrib_list[i].value = d->max_width;
			break;
		case VAConfigAttribMaxPictureHeight:
			attrib_list[i].value = d->max_height;
			break;
		default:
			attrib_list[i].value = VA_ATTRIB_NOT_SUPPORTED;
			break;
		}
	}
	return VA_STATUS_SUCCESS;
}

static VAStatus msm_CreateConfig(VADriverContextP ctx, VAProfile profile,
				 VAEntrypoint entrypoint,
				 VAConfigAttrib *attrib_list, int num_attribs,
				 VAConfigID *config_id)
{
	struct msm_config *c;
	int a;
	LOCKED(ctx);

	if (!profile_supported(d, profile))
		RETURN(VA_STATUS_ERROR_UNSUPPORTED_PROFILE);
	if (entrypoint != VAEntrypointVLD)
		RETURN(VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT);
	for (a = 0; a < num_attribs; a++)
		if (attrib_list[a].type == VAConfigAttribRTFormat &&
		    !(attrib_list[a].value & VA_RT_FORMAT_YUV420))
			RETURN(VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT);

	c = calloc(1, sizeof(*c));
	if (!c)
		RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
	c->profile = profile;
	c->entrypoint = entrypoint;
	c->rt_format = VA_RT_FORMAT_YUV420;
	*config_id = obj_add(d, OBJ_CONFIG, c);
	if (!*config_id) {
		free(c);
		RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
	}
	RETURN(VA_STATUS_SUCCESS);
}

static VAStatus msm_DestroyConfig(VADriverContextP ctx, VAConfigID config_id)
{
	struct msm_config *c;
	LOCKED(ctx);

	c = obj_get(d, OBJ_CONFIG, config_id);
	if (!c)
		RETURN(VA_STATUS_ERROR_INVALID_CONFIG);
	obj_del(d, OBJ_CONFIG, config_id);
	free(c);
	RETURN(VA_STATUS_SUCCESS);
}

static VAStatus msm_QueryConfigAttributes(VADriverContextP ctx,
					  VAConfigID config_id,
					  VAProfile *profile,
					  VAEntrypoint *entrypoint,
					  VAConfigAttrib *attrib_list,
					  int *num_attribs)
{
	struct msm_config *c;
	LOCKED(ctx);

	c = obj_get(d, OBJ_CONFIG, config_id);
	if (!c)
		RETURN(VA_STATUS_ERROR_INVALID_CONFIG);
	*profile = c->profile;
	*entrypoint = c->entrypoint;
	attrib_list[0].type = VAConfigAttribRTFormat;
	attrib_list[0].value = c->rt_format;
	*num_attribs = 1;
	RETURN(VA_STATUS_SUCCESS);
}

/* Surfaces */

static VAStatus msm_QuerySurfaceAttributes(VADriverContextP ctx,
					   VAConfigID config,
					   VASurfaceAttrib *attrib_list,
					   unsigned int *num_attribs)
{
	unsigned int n = 0;
	LOCKED(ctx);

	if (!obj_get(d, OBJ_CONFIG, config))
		RETURN(VA_STATUS_ERROR_INVALID_CONFIG);
	if (!attrib_list) {
		*num_attribs = 6;
		RETURN(VA_STATUS_SUCCESS);
	}
	if (*num_attribs < 6)
		RETURN(VA_STATUS_ERROR_MAX_NUM_EXCEEDED);

#define ATTR(t, f, v) attrib_list[n++] = (VASurfaceAttrib) { .type = (t), \
	.flags = (f), .value.type = VAGenericValueTypeInteger, .value.value.i = (v) }
	ATTR(VASurfaceAttribPixelFormat,
	     VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE, VA_FOURCC_NV12);
	ATTR(VASurfaceAttribMinWidth, VA_SURFACE_ATTRIB_GETTABLE, MIN_SIZE);
	ATTR(VASurfaceAttribMinHeight, VA_SURFACE_ATTRIB_GETTABLE, MIN_SIZE);
	ATTR(VASurfaceAttribMaxWidth, VA_SURFACE_ATTRIB_GETTABLE, d->max_width);
	ATTR(VASurfaceAttribMaxHeight, VA_SURFACE_ATTRIB_GETTABLE, d->max_height);
	ATTR(VASurfaceAttribMemoryType,
	     VA_SURFACE_ATTRIB_GETTABLE | VA_SURFACE_ATTRIB_SETTABLE,
	     VA_SURFACE_ATTRIB_MEM_TYPE_VA |
	     (d->dmabuf_surfaces ? VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2 : 0));
#undef ATTR
	*num_attribs = n;
	RETURN(VA_STATUS_SUCCESS);
}

static void free_surface(struct msm_surface *s)
{
	if (s && s->dmabuf >= 0) {
		munmap(s->data, s->size);
		close(s->dmabuf);
		if (s->memfd >= 0)
			close(s->memfd);
	} else if (s) {
		free(s->data);
	}
	free(s);
}

static void dmabuf_sync(int fd, uint64_t flags)
{
	struct dma_buf_sync sync = { .flags = flags };

	if (fd >= 0)
		ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
}

/*
 * NV12 as iris writes it (iris_buffer.c): luma stride and scanlines aligned
 * to 128 / 32, chroma scanlines to 16, the whole to 4K.
 */
static struct msm_surface *new_surface(struct msm_driver *d, unsigned int width,
				       unsigned int height)
{
	struct msm_surface *s = calloc(1, sizeof(*s));

	if (!s)
		return NULL;
	s->width = width;
	s->height = height;
	s->pitch = ALIGN(width, 128);
	s->scanlines = ALIGN(height, 32);
	s->uv_offset = s->pitch * s->scanlines;
	s->size = ALIGN(s->uv_offset + s->pitch * ALIGN((s->scanlines + 1) / 2, 16),
			4096);
	s->memfd = -1;
	s->dmabuf = d->dmabuf_surfaces ? v4l2dec_alloc_dmabuf(s->size, &s->memfd) : -1;
	if (s->dmabuf >= 0) {
		s->data = mmap(NULL, s->size, PROT_READ | PROT_WRITE, MAP_SHARED,
			       s->memfd >= 0 ? s->memfd : s->dmabuf, 0);
		if (s->data == MAP_FAILED) {
			close(s->dmabuf);
			if (s->memfd >= 0)
				close(s->memfd);
			free(s);
			return NULL;
		}
	} else if (posix_memalign((void **)&s->data, 4096, s->size)) {
		free(s);
		return NULL;
	}
	/* black, in case it is shown before anything was decoded into it */
	dmabuf_sync(s->dmabuf, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
	memset(s->data, 0, s->uv_offset);
	memset(s->data + s->uv_offset, 0x80, s->size - s->uv_offset);
	dmabuf_sync(s->dmabuf, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
	return s;
}

static VAStatus msm_CreateSurfaces2(VADriverContextP ctx, unsigned int format,
				    unsigned int width, unsigned int height,
				    VASurfaceID *surfaces,
				    unsigned int num_surfaces,
				    VASurfaceAttrib *attrib_list,
				    unsigned int num_attribs)
{
	unsigned int i;
	LOCKED(ctx);

	if (format != VA_RT_FORMAT_YUV420)
		RETURN(VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT);
	if (!width || !height || width > d->max_width || height > d->max_height)
		RETURN(VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED);
	for (i = 0; i < num_attribs; i++) {
		const VASurfaceAttrib *a = &attrib_list[i];

		if (!(a->flags & VA_SURFACE_ATTRIB_SETTABLE))
			continue;
		if (a->type == VASurfaceAttribPixelFormat &&
		    a->value.value.i != VA_FOURCC_NV12)
			RETURN(VA_STATUS_ERROR_INVALID_IMAGE_FORMAT);
		if (a->type == VASurfaceAttribMemoryType &&
		    a->value.value.i != VA_SURFACE_ATTRIB_MEM_TYPE_VA)
			RETURN(VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE);
	}

	for (i = 0; i < num_surfaces; i++) {
		struct msm_surface *s = new_surface(d, width, height);

		if (!s || !(surfaces[i] = obj_add(d, OBJ_SURFACE, s))) {
			free_surface(s);
			while (i--) {
				free_surface(obj_get(d, OBJ_SURFACE, surfaces[i]));
				obj_del(d, OBJ_SURFACE, surfaces[i]);
			}
			RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
		}
		s->id = surfaces[i];
	}
	RETURN(VA_STATUS_SUCCESS);
}

static VAStatus msm_CreateSurfaces(VADriverContextP ctx, int width, int height,
				   int format, int num_surfaces,
				   VASurfaceID *surfaces)
{
	return msm_CreateSurfaces2(ctx, format, width, height, surfaces,
				   num_surfaces, NULL, 0);
}

static void copy_picture(struct msm_surface *s, const uint8_t *src,
			 unsigned int stride, unsigned int uv_offset,
			 unsigned int width, unsigned int height)
{
	unsigned int w = s->width < width ? s->width : width;
	unsigned int h = s->height < height ? s->height : height;
	unsigned int y;

	dmabuf_sync(s->dmabuf, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE);
	for (y = 0; y < h; y++)
		memcpy(s->data + y * s->pitch, src + y * stride, w);
	for (y = 0; y < (h + 1) / 2; y++)
		memcpy(s->data + s->uv_offset + y * s->pitch,
		       src + uv_offset + y * stride, ALIGN(w, 2));
	dmabuf_sync(s->dmabuf, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE);
}

/* A decoded picture for surface s */
static void deliver(struct msm_context *c, struct msm_surface *s,
		    const struct v4l2dec_picture *pic)
{
	struct msm_surface *in;

	if (pic->slot < 0) {
		copy_picture(s, pic->data, pic->stride, pic->uv_offset,
			     pic->width, pic->height);
		return;
	}
	if ((unsigned int)pic->slot >= V4L2DEC_SLOTS)
		return;
	in = obj_get(c->drv, OBJ_SURFACE, c->slot_surface[pic->slot]);
	if (in == s || !in)
		return;
	/*
	 * iris fills the queued buffers in an order of its own (seen with
	 * reused buffer indices). Every queued buffer belongs to a surface
	 * whose picture is still pending, so the two surfaces trade their
	 * buffers: no copy, and nothing delivered gets overwritten.
	 */
	if (in->pending && in->ctx == c && !in->hidden && in->size == s->size &&
	    in->pitch == s->pitch && in->scanlines == s->scanlines &&
	    s->slot_ctx == c && s->slot < V4L2DEC_SLOTS) {
		unsigned int sslot = s->slot;
		uint8_t *data = s->data;
		int memfd = s->memfd, dmabuf = s->dmabuf;

		s->data = in->data;
		s->memfd = in->memfd;
		s->dmabuf = in->dmabuf;
		in->data = data;
		in->memfd = memfd;
		in->dmabuf = dmabuf;
		c->slot_surface[pic->slot] = s->id;
		s->slot = pic->slot;
		c->slot_surface[sslot] = in->id;
		in->slot = sslot;
		in->slot_ctx = c;
		DBG("surfaces %#x and %#x traded buffers %d and %u\n", s->id, in->id,
		    pic->slot, sslot);
		return;
	}
	if (!c->copy_warned++)
		fprintf(stderr, "msm_drv_video: picture landed in another surface\n");
	dmabuf_sync(in->dmabuf, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
	copy_picture(s, in->data, in->pitch, in->uv_offset, in->width, in->height);
	dmabuf_sync(in->dmabuf, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
}

/* Decoder output -> its surface (called from v4l2dec_poll, lock held) */
static void on_output(void *opaque, const struct v4l2dec_picture *pic)
{
	struct msm_context *c = opaque;
	struct msm_driver *d = c->drv;

	DBG("out tag %u slot %d err %d (oldest pending tag %u)\n", pic->tag, pic->slot,
	    pic->error, c->fifo_count ? c->fifo[c->fifo_head].tag : 0);
	if (pic->error && c->fifo_count)
		fprintf(stderr, "msm_drv_video: the decoder failed a picture (oldest pending "
			"tag %u)\n", c->fifo_count ? c->fifo[c->fifo_head].tag : 0);
	while (c->fifo_count) {
		unsigned int i = c->fifo_head;
		uint32_t tag = c->fifo[i].tag;
		struct msm_surface *s = obj_get(d, OBJ_SURFACE, c->fifo[i].surface);
		int mine = !pic->error && tag == pic->tag;

		/* older than everything pending: not ours to deliver */
		if (!pic->error && (int32_t)(tag - pic->tag) > 0)
			break;
		c->fifo_head = (i + 1) % MAX_PENDING;
		c->fifo_count--;
		if (s && s->ctx == c && s->pending) {
			s->pending = 0;
			s->ctx = NULL;
			/* a failed picture, or one the decoder skipped */
			s->error = !mine;
			if (mine)
				deliver(c, s, pic);
		}
		if (pic->error || mine)
			break;
	}
}

static unsigned int queue_picture(struct msm_driver *d, struct msm_context *c,
				  struct msm_surface *s, size_t len);
static unsigned int vp9_queue(struct msm_driver *d, struct msm_context *c,
			      struct msm_surface *s, const uint8_t *frame, size_t n);
static void dump_au(struct msm_context *c, size_t len, uint32_t tag);

/*
 * A VP9 frame that was decoded without being shown is wanted after all: the
 * stream shows it later with show_existing_frame, which the client does not
 * pass on. Send that one-byte frame for the reference slot holding it, so
 * the decoder outputs the picture into its surface.
 */
static int show_hidden(struct msm_driver *d, struct msm_surface *s)
{
	struct msm_context *c = s->ctx;
	unsigned int i;

	s->hidden = 0;
	for (i = 0; i < 8; i++)
		if (c->vp9_slot[i] == s->id)
			break;
	if (i == 8)
		return -1;	/* overwritten since: picture gone */
	/* frame marker, profile 0, show_existing_frame */
	return vp9_queue(d, c, s, (const uint8_t[]){ 0x88 | i }, 1) ? -1 : 0;
}

/* Lock held */
static VAStatus sync_surface(struct msm_driver *d, struct msm_surface *s)
{
	long end = now_ms() + SYNC_TIMEOUT_MS;

	if (s->pending && s->hidden && s->ctx && show_hidden(d, s)) {
		fprintf(stderr, "msm_drv_video: surface %#x: hidden VP9 frame gone\n", s->id);
		s->pending = 0;
		s->ctx = NULL;
		s->error = 1;
	}

	while (s->pending) {
		struct msm_context *c = s->ctx;
		int ret = c ? v4l2dec_poll(&c->dec, 20) : -1;

		if (ret < 0 || now_ms() > end) {
			/* rare: say what was going on */
			fprintf(stderr, "msm_drv_video: surface %#x: %s (%u pictures pending, "
				"%u in the decoder)\n", s->id,
				ret < 0 ? "decoder error" : "no picture in time",
				c ? c->fifo_count : 0, c ? c->dec.inflight : 0);
			s->pending = 0;
			s->ctx = NULL;
			s->error = 1;
			return VA_STATUS_ERROR_TIMEDOUT;
		}
	}
	return s->error ? VA_STATUS_ERROR_DECODING_ERROR : VA_STATUS_SUCCESS;
}

static VAStatus msm_DestroySurfaces(VADriverContextP ctx,
				    VASurfaceID *surface_list,
				    int num_surfaces)
{
	int i;
	LOCKED(ctx);

	for (i = 0; i < num_surfaces; i++) {
		struct msm_surface *s = obj_get(d, OBJ_SURFACE, surface_list[i]);

		if (!s)
			RETURN(VA_STATUS_ERROR_INVALID_SURFACE);
		if (s->hidden)		/* not wanted any more */
			s->pending = s->hidden = 0;
		sync_surface(d, s);
		obj_del(d, OBJ_SURFACE, surface_list[i]);
		free_surface(s);
	}
	RETURN(VA_STATUS_SUCCESS);
}

static VAStatus msm_SyncSurface(VADriverContextP ctx, VASurfaceID render_target)
{
	struct msm_surface *s;
	LOCKED(ctx);

	s = obj_get(d, OBJ_SURFACE, render_target);
	if (!s)
		RETURN(VA_STATUS_ERROR_INVALID_SURFACE);
	RETURN(sync_surface(d, s));
}

static VAStatus msm_QuerySurfaceStatus(VADriverContextP ctx,
				       VASurfaceID render_target,
				       VASurfaceStatus *status)
{
	struct msm_surface *s;
	LOCKED(ctx);

	s = obj_get(d, OBJ_SURFACE, render_target);
	if (!s)
		RETURN(VA_STATUS_ERROR_INVALID_SURFACE);
	if (s->pending && s->ctx)
		v4l2dec_poll(&s->ctx->dec, 0);
	*status = s->pending ? VASurfaceRendering : VASurfaceReady;
	RETURN(VA_STATUS_SUCCESS);
}

/* Contexts */

static VAStatus msm_CreateContext(VADriverContextP ctx, VAConfigID config_id,
				  int picture_width, int picture_height,
				  int flag, VASurfaceID *render_targets,
				  int num_render_targets, VAContextID *context)
{
	struct msm_config *cfg;
	struct msm_context *c;
	LOCKED(ctx);

	cfg = obj_get(d, OBJ_CONFIG, config_id);
	if (!cfg)
		RETURN(VA_STATUS_ERROR_INVALID_CONFIG);
	c = calloc(1, sizeof(*c));
	if (!c)
		RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
	c->drv = d;
	c->profile = cfg->profile;
	c->vp9 = cfg->profile == VAProfileVP9Profile0;
	c->hevc = cfg->profile == VAProfileHEVCMain;
	c->width = picture_width;
	c->height = picture_height;
	c->dec.fd = -1;
	c->target = VA_INVALID_SURFACE;
	*context = obj_add(d, OBJ_CONTEXT, c);
	if (!*context) {
		free(c);
		RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
	}
	RETURN(VA_STATUS_SUCCESS);
}

static void free_context(struct msm_driver *d, struct msm_context *c)
{
	unsigned int i;

	/* closing drains: pictures in flight still reach their surfaces */
	if (c->dec_open)
		v4l2dec_close(&c->dec);
	c->dec_open = 0;
	for (i = 0; i < V4L2DEC_SLOTS; i++) {
		struct msm_surface *s = obj_get(d, OBJ_SURFACE, c->slot_surface[i]);

		if (s && s->slot_ctx == c)
			s->slot_ctx = NULL;
	}
	/* pictures it never delivered */
	for (i = 0; i < c->fifo_count; i++) {
		struct msm_surface *s = obj_get(d, OBJ_SURFACE,
			c->fifo[(c->fifo_head + i) % MAX_PENDING].surface);

		if (s && s->ctx == c) {
			s->pending = 0;
			s->ctx = NULL;
			s->error = 1;
		}
	}
	if (c->dump)
		fclose(c->dump);
	for (i = 0; i < 256; i++)
		free(c->pps[i]);
	free(c->slices);
	free(c->hevcslices);
	free(c->vp9_stash);
	free(c->bs);
	free(c->au);
	free(c);
}

static VAStatus msm_DestroyContext(VADriverContextP ctx, VAContextID context)
{
	struct msm_context *c;
	LOCKED(ctx);

	c = obj_get(d, OBJ_CONTEXT, context);
	if (!c)
		RETURN(VA_STATUS_ERROR_INVALID_CONTEXT);
	obj_del(d, OBJ_CONTEXT, context);
	free_context(d, c);
	RETURN(VA_STATUS_SUCCESS);
}

/* Buffers */

static VAStatus msm_CreateBuffer(VADriverContextP ctx, VAContextID context,
				 VABufferType type, unsigned int size,
				 unsigned int num_elements, void *data,
				 VABufferID *buf_id)
{
	struct msm_buffer *b;
	size_t total = (size_t)size * num_elements;
	LOCKED(ctx);

	b = calloc(1, sizeof(*b));
	if (!b)
		RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
	b->type = type;
	b->size = size;
	b->num_elements = num_elements;
	b->sync_fd = -1;
	b->handle_fd = -1;
	b->data = malloc(total ? total : 1);
	if (!b->data || !(*buf_id = obj_add(d, OBJ_BUFFER, b))) {
		free(b->data);
		free(b);
		RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
	}
	if (data)
		memcpy(b->data, data, total);
	RETURN(VA_STATUS_SUCCESS);
}

static VAStatus msm_BufferSetNumElements(VADriverContextP ctx,
					 VABufferID buf_id,
					 unsigned int num_elements)
{
	struct msm_buffer *b;
	LOCKED(ctx);

	b = obj_get(d, OBJ_BUFFER, buf_id);
	if (!b)
		RETURN(VA_STATUS_ERROR_INVALID_BUFFER);
	if (num_elements > b->num_elements)
		RETURN(VA_STATUS_ERROR_INVALID_PARAMETER);
	b->num_elements = num_elements;
	RETURN(VA_STATUS_SUCCESS);
}

static VAStatus msm_MapBuffer(VADriverContextP ctx, VABufferID buf_id,
			      void **pbuf)
{
	struct msm_buffer *b;
	LOCKED(ctx);

	b = obj_get(d, OBJ_BUFFER, buf_id);
	if (!b)
		RETURN(VA_STATUS_ERROR_INVALID_BUFFER);
	dmabuf_sync(b->sync_fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW);
	*pbuf = b->data;
	RETURN(VA_STATUS_SUCCESS);
}

static VAStatus msm_UnmapBuffer(VADriverContextP ctx, VABufferID buf_id)
{
	struct msm_buffer *b;
	LOCKED(ctx);

	b = obj_get(d, OBJ_BUFFER, buf_id);
	if (!b)
		RETURN(VA_STATUS_ERROR_INVALID_BUFFER);
	dmabuf_sync(b->sync_fd, DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW);
	RETURN(VA_STATUS_SUCCESS);
}

static void free_buffer(struct msm_buffer *b)
{
	if (b && b->handle_fd >= 0)
		close(b->handle_fd);
	if (b && !b->external)
		free(b->data);
	free(b);
}

static VAStatus msm_DestroyBuffer(VADriverContextP ctx, VABufferID buffer_id)
{
	struct msm_buffer *b;
	LOCKED(ctx);

	b = obj_get(d, OBJ_BUFFER, buffer_id);
	if (!b)
		RETURN(VA_STATUS_ERROR_INVALID_BUFFER);
	obj_del(d, OBJ_BUFFER, buffer_id);
	free_buffer(b);
	RETURN(VA_STATUS_SUCCESS);
}

/* Decoding */

static VAStatus msm_BeginPicture(VADriverContextP ctx, VAContextID context,
				 VASurfaceID render_target)
{
	struct msm_context *c;
	struct msm_surface *s;
	LOCKED(ctx);

	c = obj_get(d, OBJ_CONTEXT, context);
	if (!c)
		RETURN(VA_STATUS_ERROR_INVALID_CONTEXT);
	s = obj_get(d, OBJ_SURFACE, render_target);
	if (!s)
		RETURN(VA_STATUS_ERROR_INVALID_SURFACE);
	if (s->hidden)			/* overwritten: never shown */
		s->pending = s->hidden = 0;
	if (s->pending)
		sync_surface(d, s);
	c->target = render_target;
	c->have_pic = 0;
	c->have_iq = 0;
	c->nslices = 0;
	c->nvp9slices = 0;
	c->nhevcslices = 0;
	c->slices_done = 0;
	c->bs_len = 0;
	RETURN(VA_STATUS_SUCCESS);
}

static int grow(void *pp, size_t *cap, size_t need, size_t elem)
{
	void **p = pp;
	size_t n = *cap ? *cap : 16;
	void *q;

	if (need <= *cap)
		return 0;
	while (n < need)
		n *= 2;
	q = realloc(*p, n * elem);
	if (!q)
		return -1;
	*p = q;
	*cap = n;
	return 0;
}

static struct msm_pps *get_pps(struct msm_context *c, unsigned int id)
{
	if (id > 255)
		return NULL;
	if (!c->pps[id])
		c->pps[id] = calloc(1, sizeof(struct msm_pps));
	return c->pps[id];
}

/* One slice NAL unit from the client's slice data */
static VAStatus add_slice(struct msm_context *c, const VASliceParameterBufferH264 *sp,
			  const uint8_t *data, size_t len)
{
	static const uint8_t sc[3] = { 0, 0, 1 };
	const uint8_t *nal = data;
	size_t nal_len = len;
	struct h264_slice_info info;
	struct msm_pps *pps;
	int has_sc = 0;
	size_t cap;

	if (len >= 3 && !data[0] && !data[1] && data[2] == 1) {
		has_sc = 1;
		nal += 3;
		nal_len -= 3;
	} else if (len >= 4 && !data[0] && !data[1] && !data[2] && data[3] == 1) {
		has_sc = 1;
		nal += 4;
		nal_len -= 4;
	}
	if (!nal_len || ((nal[0] & 0x1f) != 1 && (nal[0] & 0x1f) != 5))
		return VA_STATUS_ERROR_INVALID_PARAMETER;
	if (h264_parse_slice(nal, nal_len, &c->pic, &info))
		return VA_STATUS_ERROR_INVALID_PARAMETER;

	/* PPS defaults: VA only has the active counts of each slice */
	pps = get_pps(c, info.pps_id);
	if (!pps)
		return VA_STATUS_ERROR_ALLOCATION_FAILED;
	if (!info.num_ref_idx_override && info.slice_type != 2 &&
	    info.slice_type != 4) {
		pps->l0 = sp->num_ref_idx_l0_active_minus1;
		if (info.slice_type == 1)
			pps->l1 = sp->num_ref_idx_l1_active_minus1;
	}
	if (!c->slices_done)
		c->pps_id = info.pps_id;
	c->slices_done++;

	cap = c->bs_cap;
	if (grow(&c->bs, &cap, c->bs_len + len + 3, 1))
		return VA_STATUS_ERROR_ALLOCATION_FAILED;
	c->bs_cap = cap;
	if (!has_sc) {
		memcpy(c->bs + c->bs_len, sc, 3);
		c->bs_len += 3;
	}
	memcpy(c->bs + c->bs_len, data, len);
	c->bs_len += len;
	return VA_STATUS_SUCCESS;
}

/* VP9: the slice data is the whole frame, uncompressed header included */
static VAStatus render_vp9(struct msm_context *c, struct msm_buffer *b)
{
	const VASliceParameterBufferVP9 *sp;
	size_t cap, total = (size_t)b->size * b->num_elements;
	unsigned int k;

	switch (b->type) {
	case VAPictureParameterBufferType:
		if (b->size < sizeof(c->vp9pic))
			return VA_STATUS_ERROR_INVALID_PARAMETER;
		memcpy(&c->vp9pic, b->data, sizeof(c->vp9pic));
		c->have_pic = 1;
		break;
	case VASliceParameterBufferType:
		if (b->size < sizeof(*sp))
			return VA_STATUS_ERROR_INVALID_PARAMETER;
		for (k = 0; k < b->num_elements && c->nvp9slices < 8; k++) {
			sp = (const void *)(b->data + (size_t)k * b->size);
			c->vp9slices[c->nvp9slices].offset = sp->slice_data_offset;
			c->vp9slices[c->nvp9slices].size = sp->slice_data_size;
			c->nvp9slices++;
		}
		break;
	case VASliceDataBufferType:
		for (k = 0; k < c->nvp9slices; k++) {
			uint32_t off = c->vp9slices[k].offset, n = c->vp9slices[k].size;

			if ((size_t)off + n > total)
				return VA_STATUS_ERROR_INVALID_PARAMETER;
			cap = c->bs_cap;
			if (grow(&c->bs, &cap, c->bs_len + n, 1))
				return VA_STATUS_ERROR_ALLOCATION_FAILED;
			c->bs_cap = cap;
			memcpy(c->bs + c->bs_len, b->data + off, n);
			c->bs_len += n;
			c->slices_done++;
		}
		c->nvp9slices = 0;
		break;
	default:
		break;
	}
	return VA_STATUS_SUCCESS;
}

/* One HEVC slice segment NAL unit, its header rewritten for our SPS/PPS */
static VAStatus add_hevc_slice(struct msm_context *c, const uint8_t *data,
			       size_t len)
{
	unsigned int pps_id;
	size_t cap, n;

	if (len >= 3 && !data[0] && !data[1] && data[2] == 1) {
		data += 3;
		len -= 3;
	} else if (len >= 4 && !data[0] && !data[1] && !data[2] && data[3] == 1) {
		data += 4;
		len -= 4;
	}
	cap = c->bs_cap;
	if (grow(&c->bs, &cap, c->bs_len + len + HEVC_SLICE_GROWTH, 1))
		return VA_STATUS_ERROR_ALLOCATION_FAILED;
	c->bs_cap = cap;
	n = hevc_write_slice(c->bs + c->bs_len, &c->hevcpic, data, len, &pps_id);
	if (!n) {
		DBG("HEVC slice header not understood\n");
		return VA_STATUS_ERROR_INVALID_PARAMETER;
	}
	if (!c->slices_done)
		c->pps_id = pps_id;
	c->slices_done++;
	c->bs_len += n;
	return VA_STATUS_SUCCESS;
}

static VAStatus render_hevc(struct msm_context *c, struct msm_buffer *b)
{
	const VASliceParameterBufferHEVC *sp;
	size_t cap, total = (size_t)b->size * b->num_elements;
	unsigned int k;
	VAStatus st;

	switch (b->type) {
	case VAPictureParameterBufferType:
		if (b->size < sizeof(c->hevcpic))
			return VA_STATUS_ERROR_INVALID_PARAMETER;
		memcpy(&c->hevcpic, b->data, sizeof(c->hevcpic));
		c->have_pic = 1;
		break;
	case VAIQMatrixBufferType:
		if (b->size < sizeof(c->hevciq))
			return VA_STATUS_ERROR_INVALID_PARAMETER;
		memcpy(&c->hevciq, b->data, sizeof(c->hevciq));
		c->have_iq = 1;
		break;
	case VASliceParameterBufferType:
		if (b->size < sizeof(*sp))
			return VA_STATUS_ERROR_INVALID_PARAMETER;
		cap = c->hevcslices_cap;
		if (grow(&c->hevcslices, &cap, c->nhevcslices + b->num_elements,
			 sizeof(*c->hevcslices)))
			return VA_STATUS_ERROR_ALLOCATION_FAILED;
		c->hevcslices_cap = cap;
		for (k = 0; k < b->num_elements; k++) {
			sp = (const void *)(b->data + (size_t)k * b->size);
			c->hevcslices[c->nhevcslices].offset = sp->slice_data_offset;
			c->hevcslices[c->nhevcslices].size = sp->slice_data_size;
			c->nhevcslices++;
		}
		break;
	case VASliceDataBufferType:
		/* the data of the slice parameters rendered before it */
		if (!c->have_pic)
			return VA_STATUS_ERROR_INVALID_PARAMETER;
		for (k = 0; k < c->nhevcslices; k++) {
			uint32_t off = c->hevcslices[k].offset, n = c->hevcslices[k].size;

			if ((size_t)off + n > total)
				return VA_STATUS_ERROR_INVALID_PARAMETER;
			st = add_hevc_slice(c, b->data + off, n);
			if (st != VA_STATUS_SUCCESS)
				return st;
		}
		c->nhevcslices = 0;
		break;
	default:
		break;
	}
	return VA_STATUS_SUCCESS;
}

static VAStatus msm_RenderPicture(VADriverContextP ctx, VAContextID context,
				  VABufferID *buffers, int num_buffers)
{
	struct msm_context *c;
	int i;
	LOCKED(ctx);

	c = obj_get(d, OBJ_CONTEXT, context);
	if (!c)
		RETURN(VA_STATUS_ERROR_INVALID_CONTEXT);
	if (c->target == VA_INVALID_SURFACE)
		RETURN(VA_STATUS_ERROR_OPERATION_FAILED);

	for (i = 0; i < num_buffers; i++) {
		struct msm_buffer *b = obj_get(d, OBJ_BUFFER, buffers[i]);
		size_t cap;
		unsigned int k;

		if (!b)
			RETURN(VA_STATUS_ERROR_INVALID_BUFFER);
		if (c->vp9 || c->hevc) {
			VAStatus st = c->vp9 ? render_vp9(c, b) : render_hevc(c, b);

			if (st != VA_STATUS_SUCCESS)
				RETURN(st);
			continue;
		}
		switch (b->type) {
		case VAPictureParameterBufferType:
			if (b->size < sizeof(c->pic))
				RETURN(VA_STATUS_ERROR_INVALID_PARAMETER);
			memcpy(&c->pic, b->data, sizeof(c->pic));
			c->have_pic = 1;
			break;
		case VAIQMatrixBufferType:
			if (b->size < sizeof(c->iq))
				RETURN(VA_STATUS_ERROR_INVALID_PARAMETER);
			memcpy(&c->iq, b->data, sizeof(c->iq));
			c->have_iq = 1;
			break;
		case VASliceParameterBufferType:
			if (b->size < sizeof(*c->slices))
				RETURN(VA_STATUS_ERROR_INVALID_PARAMETER);
			cap = c->slices_cap;
			if (grow(&c->slices, &cap, c->nslices + b->num_elements,
				 sizeof(*c->slices)))
				RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
			c->slices_cap = cap;
			for (k = 0; k < b->num_elements; k++)
				memcpy(&c->slices[c->nslices++],
				       b->data + (size_t)k * b->size,
				       sizeof(*c->slices));
			break;
		case VASliceDataBufferType:
			/* the data of the slice parameters rendered before it */
			if (!c->have_pic)
				RETURN(VA_STATUS_ERROR_INVALID_PARAMETER);
			for (k = 0; k < c->nslices; k++) {
				const VASliceParameterBufferH264 *sp = &c->slices[k];
				size_t total = (size_t)b->size * b->num_elements;
				VAStatus st;

				if ((size_t)sp->slice_data_offset + sp->slice_data_size > total)
					RETURN(VA_STATUS_ERROR_INVALID_PARAMETER);
				st = add_slice(c, sp, b->data + sp->slice_data_offset,
					       sp->slice_data_size);
				if (st != VA_STATUS_SUCCESS)
					RETURN(st);
			}
			c->nslices = 0;
			break;
		default:
			break;
		}
	}
	RETURN(VA_STATUS_SUCCESS);
}

/* VP9 uncompressed header as far as show_frame and refresh_frame_flags */
static int vp9_parse(const uint8_t *p, size_t n, unsigned int *show,
		     unsigned int *refresh)
{
	size_t bit = 0;
	unsigned int profile, frame_type, error_res, intra_only = 0;

#define GET(k) ({ unsigned int v_ = 0, k_ = (k); \
	while (k_--) { if (bit >= n * 8) return -1; \
		v_ = v_ << 1 | (p[bit >> 3] >> (7 - (bit & 7)) & 1); bit++; } v_; })
	if (GET(2) != 2)
		return -1;
	profile = GET(1);
	profile |= GET(1) << 1;
	if (profile == 3)
		GET(1);
	if (GET(1)) {			/* show_existing_frame */
		*show = 1;
		*refresh = 0;
		return 0;
	}
	frame_type = GET(1);
	*show = GET(1);
	error_res = GET(1);
	if (!frame_type) {		/* key frame */
		*refresh = 0xff;
		return 0;
	}
	if (!*show)
		intra_only = GET(1);
	if (!error_res)
		GET(2);			/* reset_frame_context */
	if (intra_only) {
		GET(24);		/* sync code */
		if (profile)
			return -1;	/* colour config not parsed */
	}
	*refresh = GET(8);
#undef GET
	return 0;
}

static int au_add(struct msm_context *c, size_t *len, const void *p, size_t n)
{
	size_t cap = c->au_cap;

	if (grow(&c->au, &cap, *len + n, 1))
		return -1;
	c->au_cap = cap;
	memcpy(c->au + *len, p, n);
	*len += n;
	return 0;
}

/*
 * The decoder buffer index of a surface: fixed, so the decoder keeps its
 * dma-buf mapped; when all are taken, one not queued at the moment is
 * handed over.
 */
static unsigned int surface_slot(struct msm_driver *d, struct msm_context *c,
				 struct msm_surface *s, VASurfaceID id)
{
	unsigned int i, n;

	if (s->slot_ctx == c && s->slot < V4L2DEC_SLOTS &&
	    c->slot_surface[s->slot] == id)
		return s->slot;
	for (n = 0; n < V4L2DEC_SLOTS; n++) {
		struct msm_surface *old;

		i = (c->slot_next + n) % V4L2DEC_SLOTS;
		old = obj_get(d, OBJ_SURFACE, c->slot_surface[i]);
		if (old && old->slot_ctx == c && old->slot == i &&
		    (old->pending || (c->dec.dmabuf && c->dec.cap[i].queued)))
			continue;
		if (old && old->slot_ctx == c && old->slot == i)
			old->slot_ctx = NULL;
		c->slot_surface[i] = id;
		c->slot_next = (i + 1) % V4L2DEC_SLOTS;
		s->slot_ctx = c;
		s->slot = i;
		return i;
	}
	return V4L2DEC_SLOTS;	/* all busy: the decode fails */
}

static VAStatus msm_EndPicture(VADriverContextP ctx, VAContextID context)
{
	struct msm_context *c;
	struct msm_surface *s;
	struct msm_pps *pps;
	uint8_t nal[NAL_MAX];
	size_t len = 0, n;
	const char *why;
	VASurfaceID target;
	LOCKED(ctx);

	c = obj_get(d, OBJ_CONTEXT, context);
	if (!c)
		RETURN(VA_STATUS_ERROR_INVALID_CONTEXT);
	target = c->target;
	c->target = VA_INVALID_SURFACE;
	s = obj_get(d, OBJ_SURFACE, target);
	if (!s)
		RETURN(VA_STATUS_ERROR_INVALID_SURFACE);
	if (!c->have_pic || !c->slices_done)
		RETURN(VA_STATUS_ERROR_INVALID_PARAMETER);
	why = c->vp9 ? (c->vp9pic.profile || !c->vp9pic.pic_fields.bits.subsampling_x ||
			!c->vp9pic.pic_fields.bits.subsampling_y ?
			"VP9 other than profile 0 / 4:2:0" : NULL) :
		c->hevc ? hevc_unsupported(&c->hevcpic) : h264_unsupported(&c->pic);
	if (why) {
		fprintf(stderr, "msm_drv_video: %s%s not supported\n",
			c->vp9 ? "" : c->hevc ? "HEVC " : "H.264 ", why);
		RETURN(VA_STATUS_ERROR_UNIMPLEMENTED);
	}
	if (c->fifo_count == MAX_PENDING)
		RETURN(VA_STATUS_ERROR_OPERATION_FAILED);

	if (!c->dec_open) {
		struct v4l2dec_layout layout = {
			.stride = s->pitch, .scanlines = s->scanlines, .size = s->size,
		};
		unsigned int w = c->vp9 ? c->vp9pic.frame_width :
			c->hevc ? c->hevcpic.pic_width_in_luma_samples :
			(c->pic.picture_width_in_mbs_minus1 + 1) * 16;
		unsigned int h = c->vp9 ? c->vp9pic.frame_height :
			c->hevc ? c->hevcpic.pic_height_in_luma_samples :
			(c->pic.picture_height_in_mbs_minus1 + 1) * 16;
		uint32_t fourcc = c->vp9 ? V4L2_PIX_FMT_VP9 :
			c->hevc ? V4L2_PIX_FMT_HEVC : V4L2_PIX_FMT_H264;

		if (v4l2dec_open(&c->dec, d->dec_path, fourcc, w, h,
				 s->dmabuf >= 0 ? &layout : NULL, on_output, c))
			RETURN(VA_STATUS_ERROR_OPERATION_FAILED);
		c->dec_open = 1;
	}
	if (c->vp9) {
		unsigned int show, refresh, i;

		if (vp9_parse(c->bs, c->bs_len, &show, &refresh))
			RETURN(VA_STATUS_ERROR_INVALID_PARAMETER);
		for (i = 0; i < 8; i++)
			if (refresh >> i & 1)
				c->vp9_slot[i] = target;
		if (!show) {
			/* no picture: goes with the next frame (vp9_queue()) */
			size_t cap = c->vp9_stash_cap;

			if (c->vp9_nstash == 7) {
				fprintf(stderr, "msm_drv_video: more than 7 hidden VP9 frames in a row\n");
				RETURN(VA_STATUS_ERROR_UNIMPLEMENTED);
			}
			if (grow(&c->vp9_stash, &cap, c->vp9_stash_len + c->bs_len, 1))
				RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
			c->vp9_stash_cap = cap;
			memcpy(c->vp9_stash + c->vp9_stash_len, c->bs, c->bs_len);
			c->vp9_stash_len += c->bs_len;
			c->vp9_stash_size[c->vp9_nstash++] = c->bs_len;
			DBG("hidden frame len %zu, with the next one\n", c->bs_len);
			/* shown on demand (show_hidden()) */
			s->pending = 1;
			s->hidden = 1;
			s->error = 0;
			s->ctx = c;
			RETURN(VA_STATUS_SUCCESS);
		}
		if (vp9_queue(d, c, s, c->bs, c->bs_len))
			RETURN(VA_STATUS_ERROR_OPERATION_FAILED);
		RETURN(VA_STATUS_SUCCESS);
	}

	/* parameter sets the decoder does not have yet */
	n = c->hevc ? hevc_write_vps_sps(nal, &c->hevcpic) : h264_write_sps(nal, &c->pic);
	if (n != c->sps_len || memcmp(nal, c->sps, n)) {
		memcpy(c->sps, nal, n);
		c->sps_len = n;
		if (au_add(c, &len, nal, n))
			RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
	}
	pps = get_pps(c, c->pps_id);
	if (!pps)
		RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
	if (c->hevc)
		n = hevc_write_pps(nal, &c->hevcpic, c->have_iq ? &c->hevciq : NULL,
				   c->pps_id);
	else
		n = h264_write_pps(nal, &c->pic, c->have_iq ? &c->iq : NULL,
				   c->pps_id, pps->l0, pps->l1);
	if (!n)
		RETURN(VA_STATUS_ERROR_INVALID_PARAMETER);
	if (n != pps->len || memcmp(nal, pps->nal, n)) {
		memcpy(pps->nal, nal, n);
		pps->len = n;
		if (au_add(c, &len, nal, n))
			RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
	}
	if (au_add(c, &len, c->bs, c->bs_len))
		RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);

	if (queue_picture(d, c, s, len))
		RETURN(VA_STATUS_ERROR_OPERATION_FAILED);
	RETURN(VA_STATUS_SUCCESS);
}

/*
 * MSM_DRV_VIDEO_DUMP=<prefix>: every access unit as the decoder gets it, to
 * <prefix>.<pid>.<n>.ivf (VP9, pts = tag) or .h264 / .hevc (Annex B), for
 * replaying a failure.
 */
static void dump_au(struct msm_context *c, size_t len, uint32_t tag)
{
	static unsigned int nfiles;
	const char *prefix = getenv("MSM_DRV_VIDEO_DUMP");
	uint8_t h[32] = "DKIF";

	if (!prefix)
		return;
	if (!c->dump) {
		char path[512];

		snprintf(path, sizeof(path), "%s.%d.%u.%s", prefix, (int)getpid(),
			 nfiles++, c->vp9 ? "ivf" : c->hevc ? "hevc" : "h264");
		c->dump = fopen(path, "we");
		if (!c->dump)
			return;
		if (c->vp9) {
			h[6] = 32;
			memcpy(h + 8, "VP90", 4);
			h[12] = c->vp9pic.frame_width & 0xff;
			h[13] = c->vp9pic.frame_width >> 8;
			h[14] = c->vp9pic.frame_height & 0xff;
			h[15] = c->vp9pic.frame_height >> 8;
			h[16] = 30;	/* rate 30 / 1 */
			h[20] = 1;
			fwrite(h, 1, 32, c->dump);
		}
	}
	if (c->vp9) {
		uint8_t fh[12] = { len, len >> 8, len >> 16, len >> 24,
				   tag, tag >> 8, tag >> 16, tag >> 24 };

		/* hidden frames: pts of the next picture, they come before it */
		if (!tag)
			memcpy(fh + 4, (uint32_t[]){ c->seq + 1 }, 4);
		fwrite(fh, 1, 12, c->dump);
	}
	fwrite(c->au, 1, len, c->dump);
	fflush(c->dump);
	c->ndumped++;
}

/*
 * A VP9 frame with a picture, the hidden frames since the last one in front
 * of it as a superframe (VP9 spec, annex B), as streams carry them and
 * FFmpeg's v4l2m2m decoder hands them to iris: one buffer, one picture.
 */
static unsigned int vp9_queue(struct msm_driver *d, struct msm_context *c,
			      struct msm_surface *s, const uint8_t *frame, size_t n)
{
	unsigned int i, b, k = c->vp9_nstash, mag = 1, m = 1;
	size_t len = 0, max = n;
	uint8_t idx[2 + 4 * 8];

	if (au_add(c, &len, c->vp9_stash, c->vp9_stash_len) ||
	    au_add(c, &len, frame, n))
		return 1;
	if (k) {
		for (i = 0; i < k; i++)
			if (c->vp9_stash_size[i] > max)
				max = c->vp9_stash_size[i];
		while (mag < 4 && max >> (8 * mag))
			mag++;
		idx[0] = 0xc0 | (mag - 1) << 3 | k;	/* k + 1 frames */
		for (i = 0; i <= k; i++)
			for (b = 0; b < mag; b++)
				idx[m++] = (i < k ? c->vp9_stash_size[i] : n) >> (8 * b);
		idx[m++] = idx[0];
		if (au_add(c, &len, idx, m))
			return 1;
		c->vp9_nstash = 0;
		c->vp9_stash_len = 0;
	}
	return queue_picture(d, c, s, len);
}

/* c->au (len bytes) -> decoder, its picture into s */
static unsigned int queue_picture(struct msm_driver *d, struct msm_context *c,
				  struct msm_surface *s, size_t len)
{
	unsigned int slot;

	if (c->fifo_count == MAX_PENDING)
		return 1;
	if (!++c->seq)
		c->seq = 1;
	slot = surface_slot(d, c, s, s->id);
	DBG("queue tag %u surface %#x slot %u len %zu\n", c->seq, s->id, slot, len);
	dump_au(c, len, c->seq);
	if (v4l2dec_decode(&c->dec, c->au, len, c->seq, s->dmabuf, slot))
		return 1;
	slot = (c->fifo_head + c->fifo_count) % MAX_PENDING;
	c->fifo[slot].tag = c->seq;
	c->fifo[slot].surface = s->id;
	c->fifo_count++;
	s->pending = 1;
	s->error = 0;
	s->ctx = c;
	return 0;
}

/* Images: NV12 only, CPU access to the surface memory */

static VAStatus msm_QueryImageFormats(VADriverContextP ctx,
				      VAImageFormat *format_list,
				      int *num_formats)
{
	format_list[0] = (VAImageFormat) {
		.fourcc = VA_FOURCC_NV12, .byte_order = VA_LSB_FIRST,
		.bits_per_pixel = 12,
	};
	*num_formats = 1;
	return VA_STATUS_SUCCESS;
}

static void fill_image(VAImage *img, unsigned int width, unsigned int height,
		       unsigned int pitch, unsigned int uv_offset, size_t size)
{
	memset(img, 0, sizeof(*img));
	img->format = (VAImageFormat) { .fourcc = VA_FOURCC_NV12,
					.byte_order = VA_LSB_FIRST,
					.bits_per_pixel = 12 };
	img->width = width;
	img->height = height;
	img->data_size = size;
	img->num_planes = 2;
	img->pitches[0] = pitch;
	img->pitches[1] = pitch;
	img->offsets[0] = 0;
	img->offsets[1] = uv_offset;
}

/* Image object + its buffer; data NULL: allocate */
static VAStatus new_image(struct msm_driver *d, VAImage *out, uint8_t *data,
			  unsigned int width, unsigned int height,
			  unsigned int pitch, unsigned int uv_offset, size_t size)
{
	struct msm_image *im = calloc(1, sizeof(*im));
	struct msm_buffer *b = calloc(1, sizeof(*b));
	VABufferID bid = 0;
	VAImageID iid = 0;

	if (im && b) {
		b->type = VAImageBufferType;
		b->size = size;
		b->num_elements = 1;
		b->external = !!data;
		b->sync_fd = -1;
		b->handle_fd = -1;
		b->data = data ? data : malloc(size);
	}
	if (!im || !b || !b->data || !(bid = obj_add(d, OBJ_BUFFER, b)) ||
	    !(iid = obj_add(d, OBJ_IMAGE, im))) {
		if (bid)
			obj_del(d, OBJ_BUFFER, bid);
		free_buffer(b);
		free(im);
		return VA_STATUS_ERROR_ALLOCATION_FAILED;
	}
	fill_image(&im->image, width, height, pitch, uv_offset, size);
	im->image.image_id = iid;
	im->image.buf = bid;
	*out = im->image;
	return VA_STATUS_SUCCESS;
}

static VAStatus msm_CreateImage(VADriverContextP ctx, VAImageFormat *format,
				int width, int height, VAImage *image)
{
	unsigned int pitch = ALIGN(width, 64), h = ALIGN(height, 2);
	LOCKED(ctx);

	if (format->fourcc != VA_FOURCC_NV12)
		RETURN(VA_STATUS_ERROR_INVALID_IMAGE_FORMAT);
	if (width <= 0 || height <= 0)
		RETURN(VA_STATUS_ERROR_INVALID_PARAMETER);
	RETURN(new_image(d, image, NULL, width, height, pitch, pitch * h,
			 (size_t)pitch * h * 3 / 2));
}

static VAStatus msm_DeriveImage(VADriverContextP ctx, VASurfaceID surface,
				VAImage *image)
{
	struct msm_surface *s;
	struct msm_buffer *b;
	VAStatus st;
	LOCKED(ctx);

	s = obj_get(d, OBJ_SURFACE, surface);
	if (!s)
		RETURN(VA_STATUS_ERROR_INVALID_SURFACE);
	sync_surface(d, s);
	st = new_image(d, image, s->data, s->width, s->height, s->pitch,
		       s->uv_offset, s->size);
	b = st == VA_STATUS_SUCCESS ? obj_get(d, OBJ_BUFFER, image->buf) : NULL;
	if (b)
		b->sync_fd = s->dmabuf;	/* mapped: CPU access brackets */
	RETURN(st);
}

static VAStatus msm_DestroyImage(VADriverContextP ctx, VAImageID image)
{
	struct msm_image *im;
	LOCKED(ctx);

	im = obj_get(d, OBJ_IMAGE, image);
	if (!im)
		RETURN(VA_STATUS_ERROR_INVALID_IMAGE);
	free_buffer(obj_get(d, OBJ_BUFFER, im->image.buf));
	obj_del(d, OBJ_BUFFER, im->image.buf);
	obj_del(d, OBJ_IMAGE, image);
	free(im);
	RETURN(VA_STATUS_SUCCESS);
}

static VAStatus msm_GetImage(VADriverContextP ctx, VASurfaceID surface,
			     int x, int y, unsigned int width,
			     unsigned int height, VAImageID image)
{
	struct msm_surface *s;
	struct msm_image *im;
	struct msm_buffer *b;
	unsigned int r;
	VAImage *img;
	LOCKED(ctx);

	s = obj_get(d, OBJ_SURFACE, surface);
	im = obj_get(d, OBJ_IMAGE, image);
	if (!s)
		RETURN(VA_STATUS_ERROR_INVALID_SURFACE);
	if (!im)
		RETURN(VA_STATUS_ERROR_INVALID_IMAGE);
	img = &im->image;
	b = obj_get(d, OBJ_BUFFER, img->buf);
	if (!b)
		RETURN(VA_STATUS_ERROR_INVALID_BUFFER);
	if (x < 0 || y < 0 || (x | y) & 1 ||
	    x + width > s->width || y + height > s->height ||
	    width > img->width || height > img->height)
		RETURN(VA_STATUS_ERROR_INVALID_PARAMETER);
	sync_surface(d, s);
	if (b->data == s->data)		/* derived from this surface */
		RETURN(VA_STATUS_SUCCESS);
	dmabuf_sync(s->dmabuf, DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ);
	for (r = 0; r < height; r++)
		memcpy(b->data + img->offsets[0] + r * img->pitches[0],
		       s->data + (y + r) * s->pitch + x, width);
	for (r = 0; r < (height + 1) / 2; r++)
		memcpy(b->data + img->offsets[1] + r * img->pitches[1],
		       s->data + s->uv_offset + (y / 2 + r) * s->pitch + x,
		       ALIGN(width, 2));
	dmabuf_sync(s->dmabuf, DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ);
	RETURN(VA_STATUS_SUCCESS);
}

/*
 * DRM PRIME export (zero-copy display): the surface dma-buf, linear NV12,
 * as one layer or as luma (R8) + chroma (GR88) layers.
 */
static VAStatus msm_ExportSurfaceHandle(VADriverContextP ctx,
					VASurfaceID surface_id,
					uint32_t mem_type, uint32_t flags,
					void *descriptor)
{
	VADRMPRIMESurfaceDescriptor *desc = descriptor;
	struct msm_surface *s;
	int fd;
	LOCKED(ctx);

	s = obj_get(d, OBJ_SURFACE, surface_id);
	if (!s)
		RETURN(VA_STATUS_ERROR_INVALID_SURFACE);
	if (mem_type != VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2 || s->dmabuf < 0)
		RETURN(VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE);
	/*
	 * Firefox and mpv export before they sync. A pending picture can still
	 * land in another surface's buffer, and the two trade (deliver()): the
	 * buffer handed out has to be the one the picture ends up in.
	 */
	if (s->pending)
		sync_surface(d, s);
	fd = fcntl(s->dmabuf, F_DUPFD_CLOEXEC, 0);
	if (fd < 0)
		RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);

	memset(desc, 0, sizeof(*desc));
	desc->fourcc = VA_FOURCC_NV12;
	desc->width = s->width;
	desc->height = s->height;
	desc->num_objects = 1;
	desc->objects[0].fd = fd;
	desc->objects[0].size = s->size;
	desc->objects[0].drm_format_modifier = DRM_MOD_LINEAR;
	if (flags & VA_EXPORT_SURFACE_SEPARATE_LAYERS) {
		desc->num_layers = 2;
		desc->layers[0].drm_format = DRM_R8;
		desc->layers[0].num_planes = 1;
		desc->layers[0].pitch[0] = s->pitch;
		desc->layers[1].drm_format = DRM_GR88;
		desc->layers[1].num_planes = 1;
		desc->layers[1].offset[0] = s->uv_offset;
		desc->layers[1].pitch[0] = s->pitch;
	} else {
		desc->num_layers = 1;
		desc->layers[0].drm_format = DRM_NV12;
		desc->layers[0].num_planes = 2;
		desc->layers[0].pitch[0] = s->pitch;
		desc->layers[0].offset[1] = s->uv_offset;
		desc->layers[0].pitch[1] = s->pitch;
	}
	RETURN(VA_STATUS_SUCCESS);
}

/*
 * The older way to a dma-buf (VLC 3): a derived image's buffer as DRM PRIME,
 * with the image's offsets and pitches.
 */
static VAStatus msm_AcquireBufferHandle(VADriverContextP ctx, VABufferID buf_id,
					VABufferInfo *info)
{
	struct msm_buffer *b;
	LOCKED(ctx);

	b = obj_get(d, OBJ_BUFFER, buf_id);
	if (!b)
		RETURN(VA_STATUS_ERROR_INVALID_BUFFER);
	if (b->type != VAImageBufferType || b->sync_fd < 0 ||
	    (info->mem_type && !(info->mem_type & VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME)))
		RETURN(VA_STATUS_ERROR_UNSUPPORTED_MEMORY_TYPE);
	if (b->handle_fd < 0)
		b->handle_fd = fcntl(b->sync_fd, F_DUPFD_CLOEXEC, 0);
	if (b->handle_fd < 0)
		RETURN(VA_STATUS_ERROR_ALLOCATION_FAILED);
	info->handle = b->handle_fd;
	info->type = b->type;
	info->mem_type = VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME;
	info->mem_size = b->size;
	RETURN(VA_STATUS_SUCCESS);
}

static VAStatus msm_ReleaseBufferHandle(VADriverContextP ctx, VABufferID buf_id)
{
	struct msm_buffer *b;
	LOCKED(ctx);

	b = obj_get(d, OBJ_BUFFER, buf_id);
	if (!b)
		RETURN(VA_STATUS_ERROR_INVALID_BUFFER);
	if (b->handle_fd >= 0)
		close(b->handle_fd);
	b->handle_fd = -1;
	RETURN(VA_STATUS_SUCCESS);
}

static VAStatus msm_QuerySubpictureFormats(VADriverContextP ctx,
					   VAImageFormat *format_list,
					   unsigned int *flags,
					   unsigned int *num_formats)
{
	*num_formats = 0;
	return VA_STATUS_SUCCESS;
}

static VAStatus msm_QueryDisplayAttributes(VADriverContextP ctx,
					   VADisplayAttribute *attr_list,
					   int *num_attributes)
{
	*num_attributes = 0;
	return VA_STATUS_SUCCESS;
}

/* Not there (yet) */
#define UNIMPL return VA_STATUS_ERROR_UNIMPLEMENTED

static VAStatus msm_PutSurface(VADriverContextP ctx, VASurfaceID surface,
			       void *draw, short srcx, short srcy,
			       unsigned short srcw, unsigned short srch,
			       short destx, short desty, unsigned short destw,
			       unsigned short desth, VARectangle *cliprects,
			       unsigned int number_cliprects,
			       unsigned int flags) { UNIMPL; }
static VAStatus msm_SetImagePalette(VADriverContextP ctx, VAImageID image,
				    unsigned char *palette) { UNIMPL; }
static VAStatus msm_PutImage(VADriverContextP ctx, VASurfaceID surface,
			     VAImageID image, int src_x, int src_y,
			     unsigned int src_width, unsigned int src_height,
			     int dest_x, int dest_y, unsigned int dest_width,
			     unsigned int dest_height) { UNIMPL; }
static VAStatus msm_CreateSubpicture(VADriverContextP ctx, VAImageID image,
				     VASubpictureID *subpicture) { UNIMPL; }
static VAStatus msm_DestroySubpicture(VADriverContextP ctx,
				      VASubpictureID subpicture) { UNIMPL; }
static VAStatus msm_SetSubpictureImage(VADriverContextP ctx,
				       VASubpictureID subpicture,
				       VAImageID image) { UNIMPL; }
static VAStatus msm_SetSubpictureChromakey(VADriverContextP ctx,
					   VASubpictureID subpicture,
					   unsigned int chromakey_min,
					   unsigned int chromakey_max,
					   unsigned int chromakey_mask) { UNIMPL; }
static VAStatus msm_SetSubpictureGlobalAlpha(VADriverContextP ctx,
					     VASubpictureID subpicture,
					     float global_alpha) { UNIMPL; }
static VAStatus msm_AssociateSubpicture(VADriverContextP ctx,
					VASubpictureID subpicture,
					VASurfaceID *target_surfaces,
					int num_surfaces, short src_x,
					short src_y, unsigned short src_width,
					unsigned short src_height, short dest_x,
					short dest_y, unsigned short dest_width,
					unsigned short dest_height,
					unsigned int flags) { UNIMPL; }
static VAStatus msm_DeassociateSubpicture(VADriverContextP ctx,
					  VASubpictureID subpicture,
					  VASurfaceID *target_surfaces,
					  int num_surfaces) { UNIMPL; }
static VAStatus msm_GetDisplayAttributes(VADriverContextP ctx,
					 VADisplayAttribute *attr_list,
					 int num_attributes) { UNIMPL; }
static VAStatus msm_SetDisplayAttributes(VADriverContextP ctx,
					 VADisplayAttribute *attr_list,
					 int num_attributes) { UNIMPL; }

static VAStatus msm_Terminate(VADriverContextP ctx)
{
	struct msm_driver *d = drv(ctx);
	unsigned int t, i;

	/* contexts first: they mark their surfaces */
	for (i = 0; i < d->obj[OBJ_CONTEXT].n; i++)
		if (d->obj[OBJ_CONTEXT].p[i])
			free_context(d, d->obj[OBJ_CONTEXT].p[i]);
	for (i = 0; i < d->obj[OBJ_SURFACE].n; i++)
		free_surface(d->obj[OBJ_SURFACE].p[i]);
	for (i = 0; i < d->obj[OBJ_BUFFER].n; i++)
		free_buffer(d->obj[OBJ_BUFFER].p[i]);
	for (i = 0; i < d->obj[OBJ_CONFIG].n; i++)
		free(d->obj[OBJ_CONFIG].p[i]);
	for (i = 0; i < d->obj[OBJ_IMAGE].n; i++)
		free(d->obj[OBJ_IMAGE].p[i]);
	for (t = 0; t < OBJ_TYPES; t++)
		free(d->obj[t].p);
	pthread_mutex_destroy(&d->lock);
	free(d);
	ctx->pDriverData = NULL;
	return VA_STATUS_SUCCESS;
}

#define VA_INIT_NAME_(maj, min)	__vaDriverInit_##maj##_##min
#define VA_INIT_NAME(maj, min)	VA_INIT_NAME_(maj, min)

__attribute__((visibility("default")))
VAStatus VA_INIT_NAME(VA_MAJOR_VERSION, VA_MINOR_VERSION)(VADriverContextP ctx)
{
	struct VADriverVTable *vt = ctx->vtable;
	struct msm_driver *d = calloc(1, sizeof(*d));

	if (!d)
		return VA_STATUS_ERROR_ALLOCATION_FAILED;
	if (find_decoder(d)) {
		free(d);
		return VA_STATUS_ERROR_UNKNOWN;
	}
	pthread_mutex_init(&d->lock, NULL);
	ctx->pDriverData = d;
	debug = !!getenv("MSM_DRV_VIDEO_DEBUG");
	if (!getenv("MSM_DRV_VIDEO_COPY")) {
		int memfd, fd = v4l2dec_alloc_dmabuf(4096, &memfd);

		d->dmabuf_surfaces = fd >= 0;
		DBG("dma-buf surfaces: %s\n", fd < 0 ? "none" : memfd >= 0 ? "udmabuf" : "msm GEM");
		if (fd >= 0)
			close(fd);
		if (fd >= 0 && memfd >= 0)
			close(memfd);
	}

	ctx->version_major = VA_MAJOR_VERSION;
	ctx->version_minor = VA_MINOR_VERSION;
	ctx->max_profiles = N_PROFILES;
	ctx->max_entrypoints = 1;
	ctx->max_attributes = 4;
	ctx->max_image_formats = 1;
	ctx->max_subpic_formats = 1;
	ctx->max_display_attributes = 1;
	ctx->str_vendor = MSM_VENDOR;

#define SET(f) vt->va##f = msm_##f
	SET(Terminate);
	SET(QueryConfigProfiles);
	SET(QueryConfigEntrypoints);
	SET(GetConfigAttributes);
	SET(CreateConfig);
	SET(DestroyConfig);
	SET(QueryConfigAttributes);
	SET(CreateSurfaces);
	SET(CreateSurfaces2);
	SET(DestroySurfaces);
	SET(QuerySurfaceAttributes);
	SET(CreateContext);
	SET(DestroyContext);
	SET(CreateBuffer);
	SET(BufferSetNumElements);
	SET(MapBuffer);
	SET(UnmapBuffer);
	SET(DestroyBuffer);
	SET(BeginPicture);
	SET(RenderPicture);
	SET(EndPicture);
	SET(SyncSurface);
	SET(QuerySurfaceStatus);
	SET(PutSurface);
	SET(QueryImageFormats);
	SET(CreateImage);
	SET(DeriveImage);
	SET(DestroyImage);
	SET(SetImagePalette);
	SET(GetImage);
	SET(PutImage);
	SET(QuerySubpictureFormats);
	SET(CreateSubpicture);
	SET(DestroySubpicture);
	SET(SetSubpictureImage);
	SET(SetSubpictureChromakey);
	SET(SetSubpictureGlobalAlpha);
	SET(AssociateSubpicture);
	SET(DeassociateSubpicture);
	SET(QueryDisplayAttributes);
	SET(GetDisplayAttributes);
	SET(SetDisplayAttributes);
	SET(ExportSurfaceHandle);
	SET(AcquireBufferHandle);
	SET(ReleaseBufferHandle);
#undef SET

	return VA_STATUS_SUCCESS;
}
