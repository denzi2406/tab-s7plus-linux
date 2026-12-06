/* SPDX-License-Identifier: MIT */
/*
 * Bit writer and reader for H.264/HEVC NAL units: RBSPs are written into a
 * buffer and then escaped behind a start code; the reader runs over the
 * escaped bytes and skips emulation prevention bytes.
 */
#ifndef MSM_BITS_H
#define MSM_BITS_H

#include <stddef.h>
#include <stdint.h>

#define BW_MAX		4096
/* start code, NAL header, RBSP of BW_MAX bytes with emulation prevention */
#define NAL_MAX		(4 + 2 + BW_MAX * 3 / 2)

struct bw {
	uint8_t buf[BW_MAX];
	size_t bit;
	int overflow;
};

static inline void put_bits(struct bw *w, unsigned int n, uint32_t v)
{
	while (n--) {
		if (w->bit >= BW_MAX * 8) {
			w->overflow = 1;
			return;
		}
		if (v >> n & 1)
			w->buf[w->bit >> 3] |= 0x80 >> (w->bit & 7);
		w->bit++;
	}
}

static inline void put_ue(struct bw *w, uint32_t v)
{
	unsigned int len = 0;

	while ((v + 1) >> (len + 1))
		len++;
	put_bits(w, len, 0);
	put_bits(w, len + 1, v + 1);
}

static inline void put_se(struct bw *w, int32_t v)
{
	put_ue(w, v > 0 ? 2 * v - 1 : -2 * v);
}

/* rbsp_trailing_bits(), also byte_alignment() of an HEVC slice header */
static inline void put_trailing(struct bw *w)
{
	put_bits(w, 1, 1);
	while (w->bit & 7)
		put_bits(w, 1, 0);
}

/* len RBSP bytes with emulation prevention bytes, after a nonzero byte */
static inline size_t put_escaped(uint8_t *out, const uint8_t *in, size_t len)
{
	size_t n = 0, i;
	int zeros = 0;

	for (i = 0; i < len; i++) {
		if (zeros >= 2 && in[i] <= 3) {
			out[n++] = 3;
			zeros = 0;
		}
		out[n++] = in[i];
		zeros = in[i] ? 0 : zeros + 1;
	}
	return n;
}

/* Start code, NAL header (1 or 2 bytes), escaped RBSP; at most NAL_MAX */
static inline size_t put_nal(uint8_t *out, const uint8_t *hdr, size_t hdr_len,
			     const struct bw *w)
{
	size_t n = 0, i;

	out[n++] = 0;
	out[n++] = 0;
	out[n++] = 0;
	out[n++] = 1;
	for (i = 0; i < hdr_len; i++)
		out[n++] = hdr[i];
	return n + put_escaped(out + n, w->buf, w->bit >> 3);
}

/* Reader over the escaped bytes of a NAL unit after its header */
struct br {
	const uint8_t *p;
	size_t len, pos;	/* pos: escaped byte the next bit is in */
	unsigned int bit;
	size_t nbits;		/* RBSP bits read */
	int zeros, error;
};

static inline unsigned int get_bit(struct br *r)
{
	unsigned int v;

	if (r->pos >= r->len) {
		r->error = 1;
		return 0;
	}
	if (!r->bit) {
		if (r->zeros >= 2 && r->p[r->pos] == 3) {
			r->pos++;
			r->zeros = 0;
			if (r->pos >= r->len) {
				r->error = 1;
				return 0;
			}
		}
		r->zeros = r->p[r->pos] ? 0 : r->zeros + 1;
	}
	v = r->p[r->pos] >> (7 - r->bit) & 1;
	if (++r->bit == 8) {
		r->bit = 0;
		r->pos++;
	}
	r->nbits++;
	return v;
}

static inline uint32_t get_bits(struct br *r, unsigned int n)
{
	uint32_t v = 0;

	while (n--)
		v = v << 1 | get_bit(r);
	return v;
}

static inline uint32_t get_ue(struct br *r)
{
	unsigned int len = 0;

	while (!get_bit(r) && !r->error)
		if (++len > 31) {
			r->error = 1;
			return 0;
		}
	return ((1u << len) - 1) + get_bits(r, len);
}

#endif
