/* SPDX-License-Identifier: MIT */
/*
 * H.264 for a stateful decoder fed from VA-API: parameter sets rebuilt from
 * the VA picture parameters, slice headers parsed as far as the PPS defaults
 * they rely on.
 */
#ifndef MSM_H264_H
#define MSM_H264_H

#include <stddef.h>
#include <stdint.h>
#include <va/va.h>

/* What a slice header needs from its PPS */
struct h264_slice_info {
	unsigned int pps_id;
	unsigned int slice_type;	/* 0 P, 1 B, 2 I, 3 SP, 4 SI */
	int num_ref_idx_override;
};

/* 0 if the picture can be described by VA's parameters, else why not */
const char *h264_unsupported(const VAPictureParameterBufferH264 *pic);

/*
 * Writes an SPS / PPS NAL unit (with start code) to out (at least NAL_MAX
 * bytes, bits.h), returns its length.
 */
size_t h264_write_sps(uint8_t *out, const VAPictureParameterBufferH264 *pic);
size_t h264_write_pps(uint8_t *out, const VAPictureParameterBufferH264 *pic,
		      const VAIQMatrixBufferH264 *iq, unsigned int pps_id,
		      unsigned int num_ref_idx_l0_default_minus1,
		      unsigned int num_ref_idx_l1_default_minus1);

/* nal points at the NAL header byte; -1 if the header cannot be parsed */
int h264_parse_slice(const uint8_t *nal, size_t len,
		     const VAPictureParameterBufferH264 *pic,
		     struct h264_slice_info *info);

#endif
