// SPDX-License-Identifier: MIT
/*
 * H.264 parameter sets from VA-API picture parameters, and the start of the
 * slice header. The slices themselves go to the decoder unchanged, so the
 * rebuilt SPS/PPS only have to make the decoder parse them the same way the
 * original ones did (ITU-T H.264 7.3.2.1, 7.3.2.2, 7.3.3).
 */
#include <string.h>

#include "bits.h"
#include "h264.h"

const char *h264_unsupported(const VAPictureParameterBufferH264 *pic)
{
	if (pic->seq_fields.bits.chroma_format_idc != 1)
		return "chroma format other than 4:2:0";
	if (pic->bit_depth_luma_minus8 || pic->bit_depth_chroma_minus8)
		return "bit depth above 8";
	if (!pic->seq_fields.bits.frame_mbs_only_flag)
		return "interlaced (field/MBAFF) coding";
	if (pic->seq_fields.bits.pic_order_cnt_type == 1)
		return "pic_order_cnt_type 1 (offsets not in VA parameters)";
	return NULL;
}

size_t h264_write_sps(uint8_t *out, const VAPictureParameterBufferH264 *pic)
{
	struct bw w = { 0 };

	/*
	 * High profile decodes Constrained Baseline and Main streams too and
	 * allows every PPS field VA can describe; level 5.2 covers 4096x2304.
	 */
	put_bits(&w, 8, 100);		/* profile_idc */
	put_bits(&w, 8, 0);		/* constraint flags */
	put_bits(&w, 8, 52);		/* level_idc */
	put_ue(&w, 0);			/* seq_parameter_set_id */
	put_ue(&w, 1);			/* chroma_format_idc */
	put_ue(&w, 0);			/* bit_depth_luma_minus8 */
	put_ue(&w, 0);			/* bit_depth_chroma_minus8 */
	put_bits(&w, 1, 0);		/* qpprime_y_zero_transform_bypass */
	put_bits(&w, 1, 0);		/* seq_scaling_matrix_present (PPS has them) */
	put_ue(&w, pic->seq_fields.bits.log2_max_frame_num_minus4);
	put_ue(&w, pic->seq_fields.bits.pic_order_cnt_type);
	if (pic->seq_fields.bits.pic_order_cnt_type == 0)
		put_ue(&w, pic->seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4);
	put_ue(&w, pic->num_ref_frames);
	put_bits(&w, 1, pic->seq_fields.bits.gaps_in_frame_num_value_allowed_flag);
	put_ue(&w, pic->picture_width_in_mbs_minus1);
	put_ue(&w, pic->picture_height_in_mbs_minus1);	/* frame_mbs_only */
	put_bits(&w, 1, 1);		/* frame_mbs_only_flag */
	put_bits(&w, 1, pic->seq_fields.bits.direct_8x8_inference_flag);
	put_bits(&w, 1, 0);		/* frame_cropping_flag: clients crop */
	put_bits(&w, 1, 0);		/* vui_parameters_present_flag */
	put_trailing(&w);
	return put_nal(out, &(uint8_t){ 0x67 }, 1, &w);
}

static const uint8_t zigzag4x4[16] = {
	0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15,
};

static const uint8_t zigzag8x8[64] = {
	0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
	12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
	58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

/* VA scaling lists are in raster order (as FFmpeg keeps them), the bitstream
 * codes them in zig-zag order as deltas */
static void put_scaling_list(struct bw *w, const uint8_t *list,
			     const uint8_t *scan, unsigned int n)
{
	int last = 8;
	unsigned int i;

	put_bits(w, 1, 1);		/* scaling_list_present_flag */
	for (i = 0; i < n; i++) {
		int delta = list[scan[i]] - last;

		if (delta > 127)
			delta -= 256;
		if (delta < -128)
			delta += 256;
		put_se(w, delta);
		last = list[scan[i]];
	}
}

static int flat(const uint8_t *list, unsigned int n)
{
	while (n--)
		if (list[n] != 16)
			return 0;
	return 1;
}

size_t h264_write_pps(uint8_t *out, const VAPictureParameterBufferH264 *pic,
		      const VAIQMatrixBufferH264 *iq, unsigned int pps_id,
		      unsigned int num_ref_idx_l0_default_minus1,
		      unsigned int num_ref_idx_l1_default_minus1)
{
	int t8x8 = pic->pic_fields.bits.transform_8x8_mode_flag;
	int lists = iq && !(flat(&iq->ScalingList4x4[0][0], 6 * 16) &&
			    flat(&iq->ScalingList8x8[0][0], 2 * 64));
	struct bw w = { 0 };
	unsigned int i;

	put_ue(&w, pps_id);
	put_ue(&w, 0);			/* seq_parameter_set_id */
	put_bits(&w, 1, pic->pic_fields.bits.entropy_coding_mode_flag);
	put_bits(&w, 1, pic->pic_fields.bits.pic_order_present_flag);
	put_ue(&w, 0);			/* num_slice_groups_minus1 */
	put_ue(&w, num_ref_idx_l0_default_minus1);
	put_ue(&w, num_ref_idx_l1_default_minus1);
	put_bits(&w, 1, pic->pic_fields.bits.weighted_pred_flag);
	put_bits(&w, 2, pic->pic_fields.bits.weighted_bipred_idc);
	put_se(&w, pic->pic_init_qp_minus26);
	put_se(&w, pic->pic_init_qs_minus26);
	put_se(&w, pic->chroma_qp_index_offset);
	put_bits(&w, 1, pic->pic_fields.bits.deblocking_filter_control_present_flag);
	put_bits(&w, 1, pic->pic_fields.bits.constrained_intra_pred_flag);
	put_bits(&w, 1, pic->pic_fields.bits.redundant_pic_cnt_present_flag);
	if (t8x8 || lists ||
	    pic->second_chroma_qp_index_offset != pic->chroma_qp_index_offset) {
		put_bits(&w, 1, t8x8);
		put_bits(&w, 1, lists);	/* pic_scaling_matrix_present_flag */
		if (lists) {
			for (i = 0; i < 6; i++)
				put_scaling_list(&w, iq->ScalingList4x4[i],
						 zigzag4x4, 16);
			for (i = 0; t8x8 && i < 2; i++)
				put_scaling_list(&w, iq->ScalingList8x8[i],
						 zigzag8x8, 64);
		}
		put_se(&w, pic->second_chroma_qp_index_offset);
	}
	put_trailing(&w);
	return put_nal(out, &(uint8_t){ 0x68 }, 1, &w);
}

int h264_parse_slice(const uint8_t *nal, size_t len,
		     const VAPictureParameterBufferH264 *pic,
		     struct h264_slice_info *info)
{
	struct br r = { .p = nal + 1, .len = len ? len - 1 : 0 };
	int idr = (nal[0] & 0x1f) == 5;
	unsigned int slice_type;

	get_ue(&r);			/* first_mb_in_slice */
	slice_type = get_ue(&r) % 5;
	info->slice_type = slice_type;
	info->pps_id = get_ue(&r);
	info->num_ref_idx_override = 0;
	/* separate_colour_plane, field_pic_flag: rejected before */
	get_bits(&r, pic->seq_fields.bits.log2_max_frame_num_minus4 + 4);
	if (idr)
		get_ue(&r);		/* idr_pic_id */
	if (pic->seq_fields.bits.pic_order_cnt_type == 0) {
		get_bits(&r, pic->seq_fields.bits.log2_max_pic_order_cnt_lsb_minus4 + 4);
		if (pic->pic_fields.bits.pic_order_present_flag)
			get_ue(&r);	/* delta_pic_order_cnt_bottom, se(v) */
	}
	if (pic->pic_fields.bits.redundant_pic_cnt_present_flag)
		get_ue(&r);
	if (slice_type == 1)
		get_bit(&r);		/* direct_spatial_mv_pred_flag */
	if (slice_type == 0 || slice_type == 1 || slice_type == 3)
		info->num_ref_idx_override = get_bit(&r);
	return r.error ? -1 : 0;
}
