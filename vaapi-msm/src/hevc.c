// SPDX-License-Identifier: MIT
/*
 * HEVC parameter sets from VA-API picture parameters, and slice segment
 * headers rewritten for them (ITU-T H.265 7.3.1.2, 7.3.2.1-3, 7.3.3,
 * 7.3.4, 7.3.6, 7.3.7). The slice data goes to the decoder unchanged.
 *
 * VA has no short-term RPSs of the original SPS, which slices pick by
 * index, so the rebuilt SPS has none and every slice header gets its set
 * written out instead: the reference frames VA lists are the whole RPS of
 * the picture (clients list every picture the RPS keeps marked as
 * reference), split by POC into the negative and positive half, "used by
 * the current picture" from VA's RPS_ST_CURR_* flags. The order within each
 * half follows from the POCs, so the decoder builds the same reference
 * lists.
 *
 * Output is the client's business with VA (the decoder runs in decode order):
 * pic_output_flag is set and no_output_of_prior_pics_flag cleared, so every
 * access unit gives its picture.
 */
#include <stdint.h>
#include <string.h>

#include "bits.h"
#include "hevc.h"

/* NAL units keep their TemporalId: declare all sub-layers */
#define SUB_LAYERS	7
#define LEVEL_5_1	153

enum {
	NAL_IDR_W_RADL = 19, NAL_IDR_N_LP = 20, NAL_IRAP_FIRST = 16,
	NAL_VPS = 32, NAL_SPS = 33, NAL_PPS = 34,
};
enum { SLICE_B, SLICE_P, SLICE_I };

static unsigned int ceil_log2(unsigned int n)
{
	unsigned int b = 0;

	while (b < 32 && (1u << b) < n)
		b++;
	return b;
}

const char *hevc_unsupported(const VAPictureParameterBufferHEVC *pic)
{
	if (pic->pic_fields.bits.chroma_format_idc != 1)
		return "chroma format other than 4:2:0";
	if (pic->bit_depth_luma_minus8 || pic->bit_depth_chroma_minus8)
		return "bit depth above 8";
	if (pic->slice_parsing_fields.bits.long_term_ref_pics_present_flag &&
	    pic->num_long_term_ref_pic_sps)
		return "long-term pictures in the SPS (not in VA parameters)";
	if (pic->CurrPic.flags & VA_PICTURE_HEVC_FIELD_PIC)
		return "field pictures";
	if (pic->pic_fields.bits.tiles_enabled_flag &&
	    (pic->num_tile_columns_minus1 > 19 || pic->num_tile_rows_minus1 > 21))
		return "more tiles than VA parameters hold";
	return NULL;
}

/* profile_tier_level(1, SUB_LAYERS - 1) */
static void put_ptl(struct bw *w)
{
	unsigned int i;

	put_bits(w, 2, 0);		/* general_profile_space */
	put_bits(w, 1, 0);		/* general_tier_flag: Main */
	put_bits(w, 5, 1);		/* general_profile_idc: Main */
	put_bits(w, 32, 0x60000000);	/* compatible with Main, Main 10 */
	put_bits(w, 4, 0);		/* progressive/interlaced/...: unknown */
	put_bits(w, 32, 0);		/* 43 reserved bits, inbld flag */
	put_bits(w, 12, 0);
	put_bits(w, 8, LEVEL_5_1);	/* general_level_idc */
	for (i = 0; i < SUB_LAYERS - 1; i++)
		put_bits(w, 2, 0);	/* sub_layer_profile/level_present_flag */
	for (i = SUB_LAYERS - 1; i < 8; i++)
		put_bits(w, 2, 0);	/* reserved_zero_2bits */
}

/* {vps,sps}_sub_layer_ordering_info: VA has the DPB size only */
static void put_ordering(struct bw *w, const VAPictureParameterBufferHEVC *pic)
{
	unsigned int i;

	put_bits(w, 1, 1);		/* sub_layer_ordering_info_present_flag */
	for (i = 0; i < SUB_LAYERS; i++) {
		put_ue(w, pic->sps_max_dec_pic_buffering_minus1);
		put_ue(w, pic->sps_max_dec_pic_buffering_minus1); /* reorder: most allowed */
		put_ue(w, 0);		/* max_latency_increase_plus1: no limit */
	}
}

size_t hevc_write_vps_sps(uint8_t *out, const VAPictureParameterBufferHEVC *pic)
{
	const __typeof__(pic->pic_fields.bits) *f = &pic->pic_fields.bits;
	const __typeof__(pic->slice_parsing_fields.bits) *s =
		&pic->slice_parsing_fields.bits;
	struct bw w = { 0 };
	size_t n;

	put_bits(&w, 4, 0);		/* vps_video_parameter_set_id */
	put_bits(&w, 1, 1);		/* vps_base_layer_internal_flag */
	put_bits(&w, 1, 1);		/* vps_base_layer_available_flag */
	put_bits(&w, 6, 0);		/* vps_max_layers_minus1 */
	put_bits(&w, 3, SUB_LAYERS - 1);
	put_bits(&w, 1, 0);		/* vps_temporal_id_nesting_flag */
	put_bits(&w, 16, 0xffff);	/* vps_reserved_0xffff_16bits */
	put_ptl(&w);
	put_ordering(&w, pic);
	put_bits(&w, 6, 0);		/* vps_max_layer_id */
	put_ue(&w, 0);			/* vps_num_layer_sets_minus1 */
	put_bits(&w, 1, 0);		/* vps_timing_info_present_flag */
	put_bits(&w, 1, 0);		/* vps_extension_flag */
	put_trailing(&w);
	n = put_nal(out, (const uint8_t[]){ NAL_VPS << 1, 1 }, 2, &w);

	memset(&w, 0, sizeof(w));
	put_bits(&w, 4, 0);		/* sps_video_parameter_set_id */
	put_bits(&w, 3, SUB_LAYERS - 1);
	put_bits(&w, 1, 0);		/* sps_temporal_id_nesting_flag */
	put_ptl(&w);
	put_ue(&w, 0);			/* sps_seq_parameter_set_id */
	put_ue(&w, 1);			/* chroma_format_idc: 4:2:0 */
	put_ue(&w, pic->pic_width_in_luma_samples);
	put_ue(&w, pic->pic_height_in_luma_samples);
	put_bits(&w, 1, 0);		/* conformance_window_flag: clients crop */
	put_ue(&w, 0);			/* bit_depth_luma_minus8 */
	put_ue(&w, 0);			/* bit_depth_chroma_minus8 */
	put_ue(&w, pic->log2_max_pic_order_cnt_lsb_minus4);
	put_ordering(&w, pic);
	put_ue(&w, pic->log2_min_luma_coding_block_size_minus3);
	put_ue(&w, pic->log2_diff_max_min_luma_coding_block_size);
	put_ue(&w, pic->log2_min_transform_block_size_minus2);
	put_ue(&w, pic->log2_diff_max_min_transform_block_size);
	put_ue(&w, pic->max_transform_hierarchy_depth_inter);
	put_ue(&w, pic->max_transform_hierarchy_depth_intra);
	put_bits(&w, 1, f->scaling_list_enabled_flag);
	if (f->scaling_list_enabled_flag)
		put_bits(&w, 1, 0);	/* sps_scaling_list_data_present: PPS has them */
	put_bits(&w, 1, f->amp_enabled_flag);
	put_bits(&w, 1, s->sample_adaptive_offset_enabled_flag);
	put_bits(&w, 1, f->pcm_enabled_flag);
	if (f->pcm_enabled_flag) {
		put_bits(&w, 4, pic->pcm_sample_bit_depth_luma_minus1);
		put_bits(&w, 4, pic->pcm_sample_bit_depth_chroma_minus1);
		put_ue(&w, pic->log2_min_pcm_luma_coding_block_size_minus3);
		put_ue(&w, pic->log2_diff_max_min_pcm_luma_coding_block_size);
		put_bits(&w, 1, f->pcm_loop_filter_disabled_flag);
	}
	put_ue(&w, 0);			/* num_short_term_ref_pic_sets: in the slices */
	put_bits(&w, 1, s->long_term_ref_pics_present_flag);
	if (s->long_term_ref_pics_present_flag)
		put_ue(&w, 0);		/* num_long_term_ref_pics_sps */
	put_bits(&w, 1, s->sps_temporal_mvp_enabled_flag);
	put_bits(&w, 1, f->strong_intra_smoothing_enabled_flag);
	put_bits(&w, 1, 0);		/* vui_parameters_present_flag */
	put_bits(&w, 1, 0);		/* sps_extension_present_flag */
	put_trailing(&w);
	return n + put_nal(out + n, (const uint8_t[]){ NAL_SPS << 1, 1 }, 2, &w);
}

/* Up-right diagonal scan (6.5.3): raster positions in coding order */
static void diag_scan(uint8_t *pos, unsigned int size)
{
	unsigned int i = 0;
	int x = 0, y = 0;

	while (i < size * size) {
		while (y >= 0) {
			if (x < (int)size && y < (int)size)
				pos[i++] = y * size + x;
			y--;
			x++;
		}
		y = x;
		x = 0;
	}
}

/* VA scaling lists are in raster order (as FFmpeg keeps them), the bitstream
 * codes them in diagonal scan order as deltas; dc < 0: no DC coefficient */
static void put_scaling_list(struct bw *w, const uint8_t *list,
			     const uint8_t *scan, unsigned int n, int dc)
{
	int next = 8;
	unsigned int i;

	put_bits(w, 1, 1);		/* scaling_list_pred_mode_flag: explicit */
	if (dc >= 0) {
		put_se(w, dc - 8);	/* scaling_list_dc_coef_minus8 */
		next = dc;
	}
	for (i = 0; i < n; i++) {
		int delta = list[scan[i]] - next;

		if (delta > 127)
			delta -= 256;
		if (delta < -128)
			delta += 256;
		put_se(w, delta);
		next = list[scan[i]];
	}
}

static void put_scaling_lists(struct bw *w, const VAIQMatrixBufferHEVC *iq)
{
	uint8_t scan4[16], scan8[64];
	unsigned int m;

	diag_scan(scan4, 4);
	diag_scan(scan8, 8);
	for (m = 0; m < 6; m++)
		put_scaling_list(w, iq->ScalingList4x4[m], scan4, 16, -1);
	for (m = 0; m < 6; m++)
		put_scaling_list(w, iq->ScalingList8x8[m], scan8, 64, -1);
	for (m = 0; m < 6; m++)
		put_scaling_list(w, iq->ScalingList16x16[m], scan8, 64,
				 iq->ScalingListDC16x16[m]);
	for (m = 0; m < 2; m++)		/* matrixId 0 and 3 */
		put_scaling_list(w, iq->ScalingList32x32[m], scan8, 64,
				 iq->ScalingListDC32x32[m]);
}

size_t hevc_write_pps(uint8_t *out, const VAPictureParameterBufferHEVC *pic,
		      const VAIQMatrixBufferHEVC *iq, unsigned int pps_id)
{
	const __typeof__(pic->pic_fields.bits) *f = &pic->pic_fields.bits;
	const __typeof__(pic->slice_parsing_fields.bits) *s =
		&pic->slice_parsing_fields.bits;
	struct bw w = { 0 };
	unsigned int i;

	if (!f->scaling_list_enabled_flag)
		iq = NULL;
	put_ue(&w, pps_id);
	put_ue(&w, 0);			/* pps_seq_parameter_set_id */
	put_bits(&w, 1, s->dependent_slice_segments_enabled_flag);
	put_bits(&w, 1, s->output_flag_present_flag);
	put_bits(&w, 3, pic->num_extra_slice_header_bits);
	put_bits(&w, 1, f->sign_data_hiding_enabled_flag);
	put_bits(&w, 1, s->cabac_init_present_flag);
	put_ue(&w, pic->num_ref_idx_l0_default_active_minus1);
	put_ue(&w, pic->num_ref_idx_l1_default_active_minus1);
	put_se(&w, pic->init_qp_minus26);
	put_bits(&w, 1, f->constrained_intra_pred_flag);
	put_bits(&w, 1, f->transform_skip_enabled_flag);
	put_bits(&w, 1, f->cu_qp_delta_enabled_flag);
	if (f->cu_qp_delta_enabled_flag)
		put_ue(&w, pic->diff_cu_qp_delta_depth);
	put_se(&w, pic->pps_cb_qp_offset);
	put_se(&w, pic->pps_cr_qp_offset);
	put_bits(&w, 1, s->pps_slice_chroma_qp_offsets_present_flag);
	put_bits(&w, 1, f->weighted_pred_flag);
	put_bits(&w, 1, f->weighted_bipred_flag);
	put_bits(&w, 1, f->transquant_bypass_enabled_flag);
	put_bits(&w, 1, f->tiles_enabled_flag);
	put_bits(&w, 1, f->entropy_coding_sync_enabled_flag);
	if (f->tiles_enabled_flag) {
		put_ue(&w, pic->num_tile_columns_minus1);
		put_ue(&w, pic->num_tile_rows_minus1);
		put_bits(&w, 1, 0);	/* uniform_spacing_flag: VA has the sizes */
		for (i = 0; i < pic->num_tile_columns_minus1; i++)
			put_ue(&w, pic->column_width_minus1[i]);
		for (i = 0; i < pic->num_tile_rows_minus1; i++)
			put_ue(&w, pic->row_height_minus1[i]);
		put_bits(&w, 1, f->loop_filter_across_tiles_enabled_flag);
	}
	put_bits(&w, 1, f->pps_loop_filter_across_slices_enabled_flag);
	put_bits(&w, 1, 1);		/* deblocking_filter_control_present_flag */
	put_bits(&w, 1, s->deblocking_filter_override_enabled_flag);
	put_bits(&w, 1, s->pps_disable_deblocking_filter_flag);
	if (!s->pps_disable_deblocking_filter_flag) {
		put_se(&w, pic->pps_beta_offset_div2);
		put_se(&w, pic->pps_tc_offset_div2);
	}
	put_bits(&w, 1, !!iq);		/* pps_scaling_list_data_present_flag */
	if (iq)
		put_scaling_lists(&w, iq);
	put_bits(&w, 1, s->lists_modification_present_flag);
	put_ue(&w, pic->log2_parallel_merge_level_minus2);
	put_bits(&w, 1, s->slice_segment_header_extension_present_flag);
	put_bits(&w, 1, 0);		/* pps_extension_present_flag */
	put_trailing(&w);
	if (w.overflow)
		return 0;
	return put_nal(out, (const uint8_t[]){ NAL_PPS << 1, 1 }, 2, &w);
}

/* The short-term RPS of a picture, from VA's reference frames */
struct st_rps {
	int32_t poc[15];		/* ascending */
	uint8_t used[15];
	unsigned int n, neg, curr;	/* entries, of them before / used */
};

static void get_st_rps(const VAPictureParameterBufferHEVC *pic, struct st_rps *rps)
{
	int32_t cur = pic->CurrPic.pic_order_cnt;
	unsigned int i, j, n = 0;

	for (i = 0; i < 15; i++) {
		const VAPictureHEVC *ref = &pic->ReferenceFrames[i];
		int32_t poc = ref->pic_order_cnt;
		uint8_t used;

		if (ref->picture_id == VA_INVALID_SURFACE || poc == cur ||
		    ref->flags & (VA_PICTURE_HEVC_INVALID |
				  VA_PICTURE_HEVC_LONG_TERM_REFERENCE))
			continue;
		used = !!(ref->flags & (VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE |
					VA_PICTURE_HEVC_RPS_ST_CURR_AFTER));
		for (j = n; j > 0 && rps->poc[j - 1] > poc; j--) {
			rps->poc[j] = rps->poc[j - 1];
			rps->used[j] = rps->used[j - 1];
		}
		if (j > 0 && rps->poc[j - 1] == poc) {	/* listed twice */
			memmove(&rps->poc[j], &rps->poc[j + 1], (n - j) * sizeof(*rps->poc));
			memmove(&rps->used[j], &rps->used[j + 1], n - j);
			continue;
		}
		rps->poc[j] = poc;
		rps->used[j] = used;
		n++;
	}
	rps->n = n;
	rps->neg = rps->curr = 0;
	for (i = 0; i < n; i++) {
		rps->neg += rps->poc[i] < cur;
		rps->curr += rps->used[i];
	}
}

/* st_ref_pic_set(0): explicit, nothing to predict from */
static void put_st_rps(struct bw *w, const VAPictureParameterBufferHEVC *pic,
		       const struct st_rps *rps)
{
	int32_t prev = pic->CurrPic.pic_order_cnt;
	unsigned int i;

	put_ue(w, rps->neg);		/* num_negative_pics */
	put_ue(w, rps->n - rps->neg);	/* num_positive_pics */
	for (i = rps->neg; i > 0; i--) {	/* nearest first */
		put_ue(w, prev - rps->poc[i - 1] - 1);	/* delta_poc_s0_minus1 */
		put_bits(w, 1, rps->used[i - 1]);
		prev = rps->poc[i - 1];
	}
	prev = pic->CurrPic.pic_order_cnt;
	for (i = rps->neg; i < rps->n; i++) {
		put_ue(w, rps->poc[i] - prev - 1);	/* delta_poc_s1_minus1 */
		put_bits(w, 1, rps->used[i]);
		prev = rps->poc[i];
	}
}

/* st_ref_pic_set(idx) of a slice header when VA does not give its size */
static int skip_st_rps(struct br *r, unsigned int idx)
{
	unsigned int i, n;

	if (idx && get_bit(r))		/* inter_ref_pic_set_prediction_flag */
		return -1;		/* needs the SPS sets */
	n = get_ue(r);			/* num_negative_pics */
	n += get_ue(r);			/* num_positive_pics */
	if (n > 16)
		return -1;
	for (i = 0; i < n; i++) {
		get_ue(r);		/* delta_poc_sX_minus1 */
		get_bit(r);		/* used_by_curr_pic_sX_flag */
	}
	return r->error ? -1 : 0;
}

static void skip_pred_weight_table(struct br *r, unsigned int l0, unsigned int l1,
				   int b)
{
	uint8_t luma[15], chroma[15];
	unsigned int list, i, j, n;

	get_ue(r);			/* luma_log2_weight_denom */
	get_ue(r);			/* delta_chroma_log2_weight_denom, se(v) */
	for (list = 0; list < (b ? 2u : 1u); list++) {
		n = (list ? l1 : l0) + 1;
		for (i = 0; i < n; i++)
			luma[i] = get_bit(r);	/* luma_weight_lX_flag */
		for (i = 0; i < n; i++)
			chroma[i] = get_bit(r);	/* chroma_weight_lX_flag */
		for (i = 0; i < n; i++) {
			if (luma[i]) {
				get_ue(r);	/* delta_luma_weight_lX, se(v) */
				get_ue(r);	/* luma_offset_lX, se(v) */
			}
			for (j = 0; chroma[i] && j < 4; j++)
				get_ue(r);	/* delta_chroma_weight/offset, se(v) */
		}
	}
}

#define NO_BIT	SIZE_MAX

/* Copies the RBSP bits [from, to) of a NAL unit payload, bit zero_at as 0
 * and bit one_at as 1 */
static void copy_bits(struct bw *w, const uint8_t *p, size_t len, size_t from,
		      size_t to, size_t zero_at, size_t one_at)
{
	struct br r = { .p = p, .len = len };

	while (r.nbits < from && !r.error)
		get_bit(&r);
	while (r.nbits < to && !r.error) {
		size_t at = r.nbits;
		unsigned int v = get_bit(&r);

		put_bits(w, 1, at == zero_at ? 0 : at == one_at ? 1 : v);
	}
}

size_t hevc_write_slice(uint8_t *out, const VAPictureParameterBufferHEVC *pic,
			const uint8_t *nal, size_t len, unsigned int *pps_id)
{
	const __typeof__(pic->pic_fields.bits) *f = &pic->pic_fields.bits;
	const __typeof__(pic->slice_parsing_fields.bits) *s =
		&pic->slice_parsing_fields.bits;
	unsigned int type, slice_type, ctb_log2, ctbs, i, n, bits;
	unsigned int l0 = 0, l1 = 0, lt_curr = 0;
	int idr, dependent = 0, tmvp = 0, sao = 0, dbf_off;
	size_t rps_start = NO_BIT, rps_end = NO_BIT, end, data;
	size_t prior_at = NO_BIT, output_at = NO_BIT;	/* bits to change */
	struct st_rps rps;
	struct br r;
	struct bw w;

	if (len < 3)
		return 0;
	type = nal[0] >> 1 & 0x3f;
	if (type > 21 || (type > 9 && type < NAL_IRAP_FIRST))
		return 0;		/* not a slice segment */
	idr = type == NAL_IDR_W_RADL || type == NAL_IDR_N_LP;
	r = (struct br){ .p = nal + 2, .len = len - 2 };
	get_st_rps(pic, &rps);

	i = get_bit(&r);		/* first_slice_segment_in_pic_flag */
	if (type >= NAL_IRAP_FIRST) {
		if (get_bit(&r))	/* no_output_of_prior_pics_flag */
			prior_at = r.nbits - 1;
	}
	*pps_id = get_ue(&r);
	if (!i) {
		if (s->dependent_slice_segments_enabled_flag)
			dependent = get_bit(&r);
		ctb_log2 = pic->log2_min_luma_coding_block_size_minus3 + 3 +
			   pic->log2_diff_max_min_luma_coding_block_size;
		ctbs = ((pic->pic_width_in_luma_samples + (1u << ctb_log2) - 1) >> ctb_log2) *
		       ((pic->pic_height_in_luma_samples + (1u << ctb_log2) - 1) >> ctb_log2);
		get_bits(&r, ceil_log2(ctbs));	/* slice_segment_address */
	}
	if (r.error || *pps_id > 63)
		return 0;
	if (dependent)
		goto entry_points;

	get_bits(&r, pic->num_extra_slice_header_bits);	/* slice_reserved_flag */
	slice_type = get_ue(&r);
	if (s->output_flag_present_flag) {
		if (!get_bit(&r))	/* pic_output_flag */
			output_at = r.nbits - 1;
	}
	/* colour_plane_id: 4:2:0 only */
	if (!idr) {
		get_bits(&r, pic->log2_max_pic_order_cnt_lsb_minus4 + 4);
		rps_start = r.nbits;
		if (!get_bit(&r)) {	/* short_term_ref_pic_set_sps_flag */
			if (pic->st_rps_bits)
				for (i = 0; i < pic->st_rps_bits; i++)
					get_bit(&r);
			else if (skip_st_rps(&r, pic->num_short_term_ref_pic_sets))
				return 0;
		} else if (pic->num_short_term_ref_pic_sets > 1) {
			get_bits(&r, ceil_log2(pic->num_short_term_ref_pic_sets));
		}
		rps_end = r.nbits;
		if (s->long_term_ref_pics_present_flag) {
			/* none from the SPS (hevc_unsupported()): copied as they are */
			n = get_ue(&r);	/* num_long_term_pics */
			for (i = 0; i < n && !r.error; i++) {
				get_bits(&r, pic->log2_max_pic_order_cnt_lsb_minus4 + 4);
				lt_curr += get_bit(&r);	/* used_by_curr_pic_lt_flag */
				if (get_bit(&r))	/* delta_poc_msb_present_flag */
					get_ue(&r);
			}
		}
		if (s->sps_temporal_mvp_enabled_flag)
			tmvp = get_bit(&r);	/* slice_temporal_mvp_enabled_flag */
	}
	if (s->sample_adaptive_offset_enabled_flag) {
		sao = get_bit(&r);	/* slice_sao_luma_flag */
		sao |= get_bit(&r);	/* slice_sao_chroma_flag */
	}
	if (slice_type == SLICE_P || slice_type == SLICE_B) {
		l0 = pic->num_ref_idx_l0_default_active_minus1;
		l1 = pic->num_ref_idx_l1_default_active_minus1;
		if (get_bit(&r)) {	/* num_ref_idx_active_override_flag */
			l0 = get_ue(&r);
			if (slice_type == SLICE_B)
				l1 = get_ue(&r);
		}
		if (l0 > 14 || l1 > 14)
			return 0;
		n = rps.curr + lt_curr;	/* NumPicTotalCurr */
		if (s->lists_modification_present_flag && n > 1) {
			bits = ceil_log2(n);
			if (get_bit(&r))	/* ref_pic_list_modification_flag_l0 */
				for (i = 0; i <= l0; i++)
					get_bits(&r, bits);
			if (slice_type == SLICE_B && get_bit(&r))
				for (i = 0; i <= l1; i++)
					get_bits(&r, bits);
		}
		if (slice_type == SLICE_B)
			get_bit(&r);	/* mvd_l1_zero_flag */
		if (s->cabac_init_present_flag)
			get_bit(&r);	/* cabac_init_flag */
		if (tmvp) {
			int col_l0 = slice_type == SLICE_B ? (int)get_bit(&r) : 1;

			if ((col_l0 && l0) || (!col_l0 && l1))
				get_ue(&r);	/* collocated_ref_idx */
		}
		if ((f->weighted_pred_flag && slice_type == SLICE_P) ||
		    (f->weighted_bipred_flag && slice_type == SLICE_B))
			skip_pred_weight_table(&r, l0, l1, slice_type == SLICE_B);
		get_ue(&r);		/* five_minus_max_num_merge_cand */
	} else if (slice_type != SLICE_I) {
		return 0;
	}
	get_ue(&r);			/* slice_qp_delta, se(v) */
	if (s->pps_slice_chroma_qp_offsets_present_flag) {
		get_ue(&r);		/* slice_cb_qp_offset, se(v) */
		get_ue(&r);		/* slice_cr_qp_offset, se(v) */
	}
	dbf_off = s->pps_disable_deblocking_filter_flag;
	if (s->deblocking_filter_override_enabled_flag &&
	    get_bit(&r)) {		/* deblocking_filter_override_flag */
		dbf_off = get_bit(&r);	/* slice_deblocking_filter_disabled_flag */
		if (!dbf_off) {
			get_ue(&r);	/* slice_beta_offset_div2, se(v) */
			get_ue(&r);	/* slice_tc_offset_div2, se(v) */
		}
	}
	if (f->pps_loop_filter_across_slices_enabled_flag && (sao || !dbf_off))
		get_bit(&r);		/* slice_loop_filter_across_slices_enabled_flag */
entry_points:
	if (f->tiles_enabled_flag || f->entropy_coding_sync_enabled_flag) {
		n = get_ue(&r);		/* num_entry_point_offsets */
		if (n) {
			bits = get_ue(&r) + 1;	/* offset_len_minus1 */
			if (bits > 32)
				return 0;
			for (i = 0; i < n && !r.error; i++)
				get_bits(&r, bits);	/* entry_point_offset_minus1 */
		}
	}
	if (s->slice_segment_header_extension_present_flag) {
		n = get_ue(&r);		/* slice_segment_header_extension_length */
		for (i = 0; i < n && !r.error; i++)
			get_bits(&r, 8);
	}
	end = r.nbits;
	if (get_bit(&r) != 1)		/* byte_alignment() */
		return 0;
	while (r.bit && !r.error)
		if (get_bit(&r))
			return 0;
	if (r.error)
		return 0;
	data = 2 + r.pos;

	if (rps_start == NO_BIT && prior_at == NO_BIT && output_at == NO_BIT) {
		/* nothing to change */
		memcpy(out, (const uint8_t[]){ 0, 0, 0, 1 }, 4);
		memcpy(out + 4, nal, len);
		return len + 4;
	}
	/* the same header, the RPS written out */
	memset(&w, 0, sizeof(w));
	if (rps_start == NO_BIT) {
		copy_bits(&w, nal + 2, len - 2, 0, end, prior_at, output_at);
	} else {
		copy_bits(&w, nal + 2, len - 2, 0, rps_start, prior_at, output_at);
		put_bits(&w, 1, 0);	/* short_term_ref_pic_set_sps_flag */
		put_st_rps(&w, pic, &rps);
		copy_bits(&w, nal + 2, len - 2, rps_end, end, NO_BIT, NO_BIT);
	}
	put_trailing(&w);		/* byte_alignment() */
	if (w.overflow)
		return 0;
	/* the header ends in a nonzero byte: no escaping across into the data */
	n = put_nal(out, nal, 2, &w);
	memcpy(out + n, nal + data, len - data);
	return n + len - data;
}
