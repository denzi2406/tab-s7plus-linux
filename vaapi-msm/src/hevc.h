/* SPDX-License-Identifier: MIT */
/*
 * HEVC for a stateful decoder fed from VA-API: VPS/SPS/PPS rebuilt from the
 * VA picture parameters, slice headers rewritten with an explicit
 * short-term reference picture set, since VA does not carry the sets of the
 * original SPS that slices refer to by index.
 */
#ifndef MSM_HEVC_H
#define MSM_HEVC_H

#include <stddef.h>
#include <stdint.h>
#include <va/va.h>

#include "bits.h"

/* 0 if the picture can be described by VA's parameters, else why not */
const char *hevc_unsupported(const VAPictureParameterBufferHEVC *pic);

/*
 * Writes the VPS and SPS / a PPS NAL unit (with start codes) to out (at
 * least NAL_MAX bytes), returns the length, 0 if it does not fit.
 */
size_t hevc_write_vps_sps(uint8_t *out, const VAPictureParameterBufferHEVC *pic);
size_t hevc_write_pps(uint8_t *out, const VAPictureParameterBufferHEVC *pic,
		      const VAIQMatrixBufferHEVC *iq, unsigned int pps_id);

/* Most bytes hevc_write_slice() adds to a NAL unit */
#define HEVC_SLICE_GROWTH	(4 + BW_MAX * 3 / 2)

/*
 * One slice segment NAL unit (nal points at its 2-byte header) for the
 * parameter sets above, with start code, to out (at least len +
 * HEVC_SLICE_GROWTH bytes). Returns the length, 0 if the header cannot be
 * parsed; *pps_id: the PPS it refers to.
 */
size_t hevc_write_slice(uint8_t *out, const VAPictureParameterBufferHEVC *pic,
			const uint8_t *nal, size_t len, unsigned int *pps_id);

#endif
