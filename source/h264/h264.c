#include "h264.h"

#include <asm-generic/errno-base.h>
#include <assert.h>
#include <endian.h>
#include <immintrin.h>
#include <mmintrin.h>
#include <rte_branch_prediction.h>
#include <rte_memcpy.h>
#include <stdbit.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include <sys/types.h>

#include "bit_reader.h"
#include "rtp/parser.h"
#include "sz/arena.h"
#include "sz/common.h"
#include "sz/span.h"
#include "sz/sz_result.h"
#include "sz/sz_types.h"

typedef enum : u8
{
  NAL_TYPE_UNKNOWN = 0,
  NAL_TYPE_SINGLE,
  NAL_TYPE_STAP_A,
  NAL_TYPE_FU_A,
  NAL_UNDEFINED
} nal_packet_type_t;

static const nal_packet_type_t nal_type_table[32] = {
    [1 ... 23]  = NAL_TYPE_SINGLE,
    [24]        = NAL_TYPE_STAP_A,
    [25 ... 27] = NAL_TYPE_UNKNOWN,  // we don't support these
    [28]        = NAL_TYPE_FU_A,
    [29]        = NAL_UNDEFINED,
    [30 ... 31] = NAL_UNDEFINED,
};

typedef enum
{
  H264_NAL_UNSPECIFIED = 0,
  H264_NAL_SLICE       = 1,
  H264_NAL_IDR         = 5,
  H264_NAL_SEI         = 6,
  H264_NAL_SPS         = 7,
  H264_NAL_PPS         = 8,
  H264_NAL_AUD         = 9,
} h264_nal_content_type_t;

[[clang::internal_linkage, clang::always_inline]] static inline nal_packet_type_t get_nal_packet_type(u8 nal)
{
  return nal_type_table[nal & 0x1F];
}

[[clang::internal_linkage]] static void handle_nal_single(sz_span rtp_payload, h264_frame_t* frame)
{
  /*
     0                   1                   2                   3
     0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
    +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
    |F|NRI|  Type   |                                               |
    +-+-+-+-+-+-+-+-+                                               |
    |                                                               |
    |               Bytes 2..n of a single NAL unit                 |
    |                                                               |
    |                               +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
    |                               :...OPTIONAL RTP padding        |
    +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
    Figure 2.  RTP payload format for single NAL unit packet
    RFC 6184 section 5.6
   */

  u8* ptr = sz_arena_alloc(&frame->arena, rtp_payload.len);
  if(!ptr)  // todo: handle error
    return;

  // layout is 00 00 01 | nal_header | rest
  ptr[0] = 0;
  ptr[1] = 0;
  ptr[2] = 1;
  rte_memcpy(ptr + 3, rtp_payload.ptr, rtp_payload.len);
}

[[clang::internal_linkage]] static void handle_nal_fu_a(sz_span rtp_payload)
{
  /*
     this payload type allows fragmenting a NAL unit into several RTP packets.
     Fragmentation is defined only for a single NAL unit and not for any
     aggregation packets
     Fragments of the same NAL unit MUST be sent in consecutive order with
     ascending RTP sequence numbers (with no other RTP packets within the
     same RTP packet stream being sent between the first and last fragment).

     NAL unit MUST be reassembled in RTP sequence number order.

     0                   1                   2                   3
     0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
    +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
    | FU indicator  |   FU header   |                               |
    +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+                               |
    |                                                               |
    |                         FU payload                            |
    |                                                               |
    |                               +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
    |                               :...OPTIONAL RTP padding        |
    +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+

    Figure 14.  RTP payload format for FU-A
    FU indicator layout is same as regualar NAL header

    FU header is defined like this:
    +---------------+
    |S|E|R|  Type   |
    +---------------+

    S: 1 bit
     when set to one, the start bit indicates the start of a fragmented NAL unit basically the first
     packet of FU-A will have S = 1

    E: 1 bit
      when set to one, the End bit indicates the end of a fragmented NAL unit i.e., the last byte of
      the payload is also the last byte of the fragmented NAL unit.

    R: 1 bit
      Reserved bit MUST be equal to 0 and MUST be ignored by the receiver.

    Type 5 bits
      The NAL unit payload type
    */

  const u8* fu_header = sz_span_at(rtp_payload, 1);
  if(fu_header == nullptr)
    return;

  // const u8 pt = *fu_header & 0x1F;
  // const u8 start = (*fu_header >> 7) & 0x01;
  // const u8 end = (*fu_header >> 6) & 0x01;

  // start = 1, end = 0 -> start of fragmented packet
  // start = 0, end = 0 -> middle of fragmented packet
  // start = 0, end = 1 -> end of fragment packet
}

h264_result h264_prepare_for_frame(usize payload_capacity, h264_frame_t* frame)
{
  struct sz_arena_config cfg = {.capacity = payload_capacity, .flags = ARENA_FLAG_HUGE_PAGES, .pre_fault = true};
  if(sz_arena_init(&cfg, &frame->arena) != 0)
    return SZ_H264_MEMORY_ERROR;
  return SZ_H264_OK;
}

static bool read_ue_slow(bitreader* br, u32* out)
{
  u64      pos = br->pos;
  unsigned z   = 0;

  for(;;)
  {
    if(pos >= br->size_bits)
      return false;
    if(get_bit(br->data, pos++))
      break;
    if(++z > 31)
      return false;
  }
  if(pos + z > br->size_bits)
    return false;

  u64 suffix = 0;
  for(unsigned i = 0; i < z; i++)
    suffix = (suffix << 1) | get_bit(br->data, pos++);

  *out    = (u32)(((1ull << z) - 1) + suffix);
  br->pos = pos;
  return true;
}

static __always_inline bool read_ue(bitreader* br, u32* out)
{
  // Exp-Golomb
  // [ leading zeros ][ 1 ][ information bits ]
  const u64 pos = br->pos;
  if(unlikely(pos >= br->size_bits))
    return false;

  u64 word;
  __builtin_memcpy(&word, br->data + (pos >> 3), sizeof word);
  word = __builtin_bswap64(word) << (pos & 7);  // >= 57 valid bits

  if(likely(word != 0))
  {  // clz(0) is UB
    const unsigned z = (unsigned)__builtin_clzll(word);
    if(z <= 28)
    {  // 2z+1 <= 57
      const unsigned len = 2 * z + 1;
      if(pos + len > br->size_bits)
        return false;

      // The 2z+1 bits read as one integer are (1<<z) | suffix,
      // and ue value = (1<<z) - 1 + suffix = that integer - 1.
      const u64 code = word >> (64 - len);
      *out           = (u32)(code - 1);
      br->pos        = pos + len;
      return true;
    }
  }
  return read_ue_slow(br, out);
}

static inline u32 read_ue_s(bitreader* br)
{
  u32 v = 0;
  if(br->err || !read_ue(br, &v))
  {
    br->err = true;
    return 0;
  }
  return v;
}

// se(v): 0, 1, -1, 2, -2, ... mapped from ue
static __always_inline bool read_se(bitreader* br, i32* out)
{
  u32 k;
  if(!read_ue(br, &k))
    return false;
  *out = (k & 1) ? (i32)((k >> 1) + 1) : -(i32)(k >> 1);
  return true;
}

static inline u32 read_se_s(bitreader* br)
{
  i32 v = 0;
  if(br->err || !read_se(br, &v))
  {
    br->err = true;
    return 0;
  }
  return v;
}

static __always_inline u32 read_u(bitreader* br, unsigned n)
{
  if(unlikely(br->err || br->pos > br->size_bits || n > br->size_bits - br->pos))
  {
    br->err = true;
    return 0;
  }

  u64 word;
  memcpy(&word, br->data + (br->pos >> 3), sizeof word);
  word = be64toh(word) << (br->pos & 7);
  br->pos += n;
  return (u32)(word >> (64 - n));
}

static __always_inline void skip_bits(bitreader* br, uint64_t n)
{
  if(br->err || br->pos + n > br->size_bits)
  {
    br->err = true;
    return;
  }
  br->pos += n;
}

static __always_inline bool scaling_list(bitreader* br, u8* scaling_list, unsigned size_of_scaling_list)
{
  unsigned last_scale                      = 8;
  unsigned next_scale                      = 8;
  bool     use_default_scaling_matrix_flag = false;

  for(unsigned j = 0; j < size_of_scaling_list; ++j)
  {
    if(next_scale != 0)
    {
      u8 delta_scale                  = read_u(br, 1);
      next_scale                      = (last_scale + delta_scale + 256) % 256;
      use_default_scaling_matrix_flag = (j == 0 && next_scale == 0);
    }
    scaling_list[j] = (next_scale == 0) ? last_scale : next_scale;
    last_scale      = scaling_list[j];
  }
  return use_default_scaling_matrix_flag;
}

static inline struct h264_hrd_parameters h264_hrd_parameters(bitreader* br)
{
  struct h264_hrd_parameters out = {0};
  out.cpb_cnt_minus1             = read_ue_s(br);
  assert(out.cpb_cnt_minus1 < 31);

  skip_bits(br, 8);  // // bit_rate_scale u(4) + cpb_size_scale u(4)

  for(u32 sched_sel_idx = 0; sched_sel_idx <= out.cpb_cnt_minus1; sched_sel_idx++)
  {
    out.bit_rate_value_minus1[sched_sel_idx] = read_ue_s(br);
    out.cpb_size_value_minus1[sched_sel_idx] = read_ue_s(br);
    out.cbr_flag[sched_sel_idx]              = read_u(br, 1);
  }

  out.initial_cpb_removal_delay_length_minus1 = read_u(br, 5);
  out.cpb_removal_delay_length_minus1         = read_u(br, 5);
  out.dpb_output_delay_length_minus1          = read_u(br, 5);
  out.time_offset_length                      = read_u(br, 5);

  return out;
}

static inline struct h264_vui h264_vui_parameters(bitreader* br)
{
  struct h264_vui vui = {0};

  if(read_u(br, 1))
  {
#define Extended_SAR 255
    if(read_u(br, 1) == Extended_SAR)
    {
      (void)read_u(br, 16);
      (void)read_u(br, 16);
    }
#undef Extended_SAR
  }

  if(read_u(br, 1))
    skip_bits(br, 1);

  if(read_u(br, 1))
  {
    skip_bits(br, 3);  // video format

    vui.video_full_range_flag = read_u(br, 1);
    if(read_u(br, 1))
    {  // colour_description_present_flag
      vui.colour_primaries         = read_u(br, 1);
      vui.transfer_characteristics = read_u(br, 1);
      vui.matrix_coefficients      = read_u(br, 1);
    }
    else
    {
      vui.colour_primaries         = 2;
      vui.transfer_characteristics = 2;
      vui.matrix_coefficients      = 2;
    }
  }

  if(read_u(br, 1))
  {  // chroma_loc_info_present_flag
    // skip chroma_sample_loc_type_top_field and chroma_sample_loc_type_bottom_field
    (void)read_ue_s(br);
    (void)read_ue_s(br);
  }

  if(read_u(br, 1))
  {  // timing_info_present_flag
    (void)read_u(br, 32);
    (void)read_u(br, 32);
    (void)read_u(br, 1);
  }

  u8 nal_hrd_parameters_present_flag = read_u(br, 1);
  u8 vcl_hrd_parameters_present_flag = read_u(br, 1);

  if(nal_hrd_parameters_present_flag)
    (void)h264_hrd_parameters(br);

  if(vcl_hrd_parameters_present_flag)
    (void)h264_hrd_parameters(br);

  if(nal_hrd_parameters_present_flag || vcl_hrd_parameters_present_flag)
    skip_bits(br, 1);  // low_delay_hrd_flag

  skip_bits(br, 1);  // pic_struct_present_flag

  if(read_u(br, 1))
  {                    // bitstream_restriction_flag
    skip_bits(br, 1);  // motion_vectors_over_pic_boundaries_flag
    read_ue_s(br);     // max_bytes_per_pic_denom
    read_ue_s(br);     // max_bits_per_mb_denom
    read_ue_s(br);     // log2_max_mv_length_horizontal
    read_ue_s(br);     // log2_max_mv_length_vertical
    read_ue_s(br);     // max_num_reorder_frames
    read_ue_s(br);     // max_dec_frame_buffering
  }
  return vui;
}

sz_no_discard h264_sps_result h264_parse_sps(sz_span data)
{
  // (note): all fields inside sps is Inferred to 0 when not present.
  struct h264_sequence_parameter_set sps = {};

  sps.profile_idc          = data.ptr[0];
  sps.constraint_set_flags = data.ptr[1];
  sps.level_idc            = data.ptr[2];

  bitreader bit_reader;
  br_init(&bit_reader, data.ptr + 3, data.len - 3);

#define ue_s() read_ue_s(&bit_reader)
#define se_s() read_se_s(&bit_reader)
#define u_s(n) read_u(&bit_reader, n)

  sps.seq_parameter_set_id = ue_s();

  if(unlikely(sps.seq_parameter_set_id > 31))
    return sz_err(h264_sps_result, SZ_H264_INVALID_SYNTAX);

  switch(sps.profile_idc)
  {
    // (todo): use lookup table for clarity
    case H264_PROFILE_HIGH:
    case H264_PROFILE_HIGH_10:
    case H264_PROFILE_HIGH_422:
    case H264_PROFILE_HIGH_444_PREDICTIVE:
    case H264_PROFILE_CAVLC_444_INTRA:
    case H264_PROFILE_SCALABLE_BASELINE:
    case H264_PROFILE_SCALABLE_HIGH:
    case H264_PROFILE_MULTIVIEW_HIGH:
    case H264_PROFILE_STEREO_HIGH:
    case H264_PROFILE_MULTIVIEW_DEPTH_HIGH:
    case H264_PROFILE_ENHANCED_MULTIVIEW_DEPTH_HIGH:
    case H264_PROFILE_MFC_HIGH:
    case H264_PROFILE_MFC_DEPTH_HIGH:
      sps.chroma_format_idc = ue_s();

      if(unlikely(sps.chroma_format_idc > 3))
        return sz_err(h264_sps_result, SZ_H264_INVALID_SYNTAX);

      /* Inferred to be 0 when not present. */
      if(sps.chroma_format_idc == 3)
        sps.separate_colour_plane_flag = u_s(1);

      /* Inferred to be 0 when not present. */
      sps.bit_depth_luma_minus8   = ue_s();
      sps.bit_depth_chroma_minus8 = ue_s();

      if(unlikely(sps.bit_depth_luma_minus8 > 6 || sps.bit_depth_chroma_minus8 > 6))
        return sz_err(h264_sps_result, SZ_H264_INVALID_SYNTAX);

      sps.qpprime_y_zero_transform_bypass_flag = u_s(1);
      sps.seq_scaling_matrix_present_flag      = u_s(1);

      if(sps.seq_scaling_matrix_present_flag)
      {
        for(int i = 0; i < ((sps.chroma_format_idc != 3) ? 8 : 12); ++i)
        {
          sps.seq_scaling_list_present_flag[i] = u_s(1);

          /* equal to 1 specifies that the syntax structure for scaling list i is present in the sequence
          parameter set. */
          if(sps.seq_scaling_list_present_flag[i])
          {
            if(i < 6)
              sps.use_default_scaling_matrix_flag[i] = scaling_list(&bit_reader, sps.scaling_list_4x4[i], 16);
            else
              sps.use_default_scaling_matrix_flag[i] = scaling_list(&bit_reader, sps.scaling_list_8x8[i - 6], 64);
          }  // <- if sps.seq_scaling_list_present_flag[i]
        }  // <- for loop
      }  // <- if sps.seq_scaling_matrix_present_flag
      break;

    default:
      /* default value of chroma_format_idc must needs to be 1 if it does not exists */
      sps.chroma_format_idc = 1;
      break;
  }

  sps.log2_max_frame_num_minus4 = ue_s();
  sps.pic_order_cnt_type        = ue_s();

  /* The value of pic_order_cnt_type shall be in the range of 0 to 2, inclusive. */
  if(unlikely(sps.pic_order_cnt_type > 2))
    return sz_err(h264_sps_result, SZ_H264_INVALID_SYNTAX);

  if(sps.pic_order_cnt_type == 0)
  {
    /* specs says: The value of log2_max_pic_order_cnt_lsb_minus4 shall be in the range of 0 to 12, inclusive. */
    if(unlikely((sps.log2_max_pic_order_cnt_lsb_minus4 = ue_s()) > 12))
      return sz_err(h264_sps_result, SZ_H264_INVALID_SYNTAX);

    sps.max_pic_order_cnt_lsb = 1u << (sps.log2_max_pic_order_cnt_lsb_minus4 + 4);
  }
  else if(sps.pic_order_cnt_type == 1)
  {
    sps.delta_pic_order_always_zero_flag = u_s(1);
    sps.offset_for_non_ref_pic           = se_s();
    sps.offset_for_top_to_bottom_field   = se_s();

    if(unlikely(sps.offset_for_non_ref_pic == INT32_MIN || sps.offset_for_top_to_bottom_field == INT32_MIN))
      return sz_err(h264_sps_result, SZ_H264_ERR_OUT_OF_RANGE);

    sps.num_ref_frames_in_pic_order_cnt_cycle = ue_s();
  }

  if(unlikely(sps.num_ref_frames_in_pic_order_cnt_cycle > 255))
    return sz_err(h264_sps_result, SZ_H264_ERR_BAD_REF_FRAMES);

  for(u32 i = 0; i < sps.num_ref_frames_in_pic_order_cnt_cycle; ++i)
  {
    sps.offset_for_ref_frame[i] = se_s();

    if(unlikely(sps.offset_for_ref_frame[i] == INT32_MIN))
      return sz_err(h264_sps_result, SZ_H264_ERR_OUT_OF_RANGE);
  }

  sps.max_num_ref_frames                   = ue_s();
  sps.gaps_in_frame_num_value_allowed_flag = u_s(1);
  sps.pic_width_in_mbs_minus1              = ue_s();
  sps.pic_height_in_map_units_minus1       = ue_s();
  sps.frame_mbs_only_flag                  = u_s(1);


  if(!sps.frame_mbs_only_flag)
    sps.mb_adaptive_frame_field_flag = u_s(1);

  sps.direct_8x8_inference_flag = u_s(1);
  if(unlikely(sps.frame_mbs_only_flag == 0 && sps.direct_8x8_inference_flag != 1))
    return sz_err(h264_sps_result, SZ_H264_INVALID_SYNTAX);

  sps.frame_cropping_flag = u_s(1);

  if(sps.frame_cropping_flag)
  {
    sps.frame_crop_left_offset   = ue_s();
    sps.frame_crop_right_offset  = ue_s();
    sps.frame_crop_top_offset    = ue_s();
    sps.frame_crop_bottom_offset = ue_s();
  }

  sps.vui_parameters_present_flag = u_s(1);

  if(sps.vui_parameters_present_flag)
  {
    sps.vui         = h264_vui_parameters(&bit_reader);
    sps.vui_present = true;
  }

  // derived variables
  sps.qp_bd_offset_y = 6 * (i32)sps.bit_depth_luma_minus8;
  sps.qp_bd_offset_c = 6 * (i32)sps.bit_depth_chroma_minus8;

  /* refer to A.3 levels in Annex A */
  const bool constraint_set_flag_3 = (sps.constraint_set_flags >> 4) & 1u;
  const bool b_is_level_1b = sps.level_idc == 11 && constraint_set_flag_3
                             && (sps.profile_idc == H264_PROFILE_BASELINE || sps.profile_idc == H264_PROFILE_MAIN
                                 || sps.profile_idc == H264_PROFILE_EXTENDED);

  const u32 pic_width_in_mbs        = sps.pic_width_in_mbs_minus1 + 1;
  const u32 pic_height_in_map_units = sps.pic_height_in_map_units_minus1 + 1;
  const u32 frame_height_in_mbps    = (2 - sps.frame_mbs_only_flag) * pic_height_in_map_units;
  const u32 max_dpb_mbs             = max_dpb_mbs_table[b_is_level_1b ? 9 : sps.level_idc];
  sps.max_dbp_frames                = sz_min(max_dpb_mbs / (pic_width_in_mbs * frame_height_in_mbps), (u32)16);

  if(unlikely(sps.max_num_ref_frames > sps.max_dbp_frames))
    return sz_err(h264_sps_result, SZ_H264_ERR_OUT_OF_RANGE);

  if(unlikely(bit_reader.err))
    return sz_err(h264_sps_result, SZ_H264_ERR_TRUNCATED);

#undef ue_s
#undef se_s
#undef u_s

  return sz_ok(h264_sps_result, sps);
}

/* A.2 profiles in Annex A */
h264_result static inline h264_validate_profile(const struct h264_sequence_parameter_set* sps,
    const struct h264_picture_parameter_set*                                              pps,
    const struct h264_slice_header*                                                       slice_hdr,
    const u8                                                                              nal_unit_type)
{
  const u8 slice_type = slice_hdr->slice_type % 5;
  switch(sps->profile_idc)
  {
    case H264_PROFILE_BASELINE:
      if(unlikely(nal_unit_type != H264_NAL_SLICE && nal_unit_type != H264_NAL_IDR))
        return SZ_H264_ERR_BAD_NAL;

      if(unlikely((slice_type != H264_SLICE_I && slice_type != H264_SLICE_P) || sps->frame_mbs_only_flag != 1))
        return SZ_H264_INVALID_SYNTAX;

      if(unlikely((pps->weighted_pred_flag != 0 && pps->weighted_bipred_idc != 0) || pps->entropy_coding_mode_flag != 0
                  || pps->num_slice_groups_minus1 > 7))
        return SZ_H264_INVALID_SYNTAX;

      /* (todo): The syntax elements transform_8x8_mode_flag, pic_scaling_matrix_present_flag, and
      second_chroma_qp_index_offset shall not be present in picture parameter sets. */

      /* (note): I am skipping The syntax element level_prefix shall not be greater than 15 (when present). check */

      break;

    case H264_PROFILE_MAIN:
      if(unlikely(slice_type != H264_SLICE_I && slice_type != H264_SLICE_P && slice_type != H264_SLICE_B))
        return SZ_H264_INVALID_SYNTAX;

      if(unlikely(nal_unit_type != H264_NAL_SLICE && nal_unit_type != H264_NAL_IDR))
        return SZ_H264_ERR_BAD_NAL;

      /* (todo): Arbitrary slice order is not allowed. */

      /* (todo): The syntax elements chroma_format_idc, bit_depth_luma_minus8, bit_depth_chroma_minus8,
      qpprime_y_zero_transform_bypass_flag, and seq_scaling_matrix_present_flag shall not be present in sequence
      parameter sets. */

      if(pps->num_slice_groups_minus1 != 0 || pps->redundant_pic_cnt_present_flag != 0)
        return SZ_H264_INVALID_SYNTAX;

      /* (todo): The syntax elements transform_8x8_mode_flag, pic_scaling_matrix_present_flag, and
      second_chroma_qp_index_offset shall not be present in picture parameter sets. */

      /* (todo): The syntax element level_prefix shall not be greater than 15 (when present). */

      break;

    case H264_PROFILE_HIGH:
      if(unlikely(slice_type != H264_SLICE_I && slice_type != H264_SLICE_P && slice_type != H264_SLICE_B))
        return SZ_H264_INVALID_SYNTAX;

      if(unlikely(nal_unit_type != H264_NAL_SLICE && nal_unit_type != H264_NAL_IDR))
        return SZ_H264_ERR_BAD_NAL;

      if(unlikely(pps->num_slice_groups_minus1 != 0 || pps->redundant_pic_cnt_present_flag != 0))
        return SZ_H264_INVALID_SYNTAX;

      if(unlikely(sps->chroma_format_idc > 1 || sps->bit_depth_luma_minus8 != 0 || sps->bit_depth_chroma_minus8 != 0
                  || sps->qpprime_y_zero_transform_bypass_flag != 0))
        return SZ_H264_INVALID_SYNTAX;

      break;

    case H264_PROFILE_EXTENDED:
      if(unlikely(sps->direct_8x8_inference_flag != 1))
        return SZ_H264_INVALID_SYNTAX;

      /* (todo): The syntax elements chroma_format_idc, bit_depth_luma_minus8, bit_depth_chroma_minus8,
      qpprime_y_zero_transform_bypass_flag, and seq_scaling_matrix_present_flag shall not be present in sequence
      parameter sets */

      if(pps->entropy_coding_mode_flag != 0 || pps->num_slice_groups_minus1 > 7)
        return SZ_H264_INVALID_SYNTAX;

      break;

    default:
      break;
  }

  return SZ_H264_OK;
}

static void h264_vui_dump(const struct h264_vui* vui)
{
  printf("========== H264 VUI ==========\n");

  printf("video_full_range_flag: %u\n", vui->video_full_range_flag);
  printf("colour_primaries: %u\n", vui->colour_primaries);
  printf("transfer_characteristics: %u\n", vui->transfer_characteristics);
  printf("matrix_coefficients: %u\n", vui->matrix_coefficients);

  printf("max_num_reorder_frames: %u\n", vui->max_num_reorder_frames);
  printf("max_dec_frame_buffering: %u\n", vui->max_dec_frame_buffering);
}

static void h264_sps_dump(const struct h264_sequence_parameter_set* sps)
{
  printf("========== H264 SPS ==========\n");

  printf("profile_idc: %u\n", sps->profile_idc);
  printf("constraint_set_flags: 0x%02X\n", sps->constraint_set_flags);
  printf("level_idc: %u\n", sps->level_idc);

  printf("seq_parameter_set_id: %u\n", sps->seq_parameter_set_id);

  printf("chroma_format_idc: %u\n", sps->chroma_format_idc);
  printf("separate_colour_plane_flag: %u\n", sps->separate_colour_plane_flag);

  printf("bit_depth_luma_minus8: %u\n", sps->bit_depth_luma_minus8);
  printf("bit_depth_chroma_minus8: %u\n", sps->bit_depth_chroma_minus8);

  printf("qpprime_y_zero_transform_bypass_flag: %u\n", sps->qpprime_y_zero_transform_bypass_flag);

  printf("seq_scaling_matrix_present_flag: %u\n", sps->seq_scaling_matrix_present_flag);

  for(int i = 0; i < 12; ++i)
  {
    printf("seq_scaling_list_present_flag[%d]: %u\n", i, sps->seq_scaling_list_present_flag[i]);
  }

  printf("log2_max_frame_num_minus4: %u\n", sps->log2_max_frame_num_minus4);
  printf("pic_order_cnt_type: %u\n", sps->pic_order_cnt_type);
  printf("log2_max_pic_order_cnt_lsb_minus4: %u\n", sps->log2_max_pic_order_cnt_lsb_minus4);

  printf("delta_pic_order_always_zero_flag: %u\n", sps->delta_pic_order_always_zero_flag);

  printf("offset_for_non_ref_pic: %d\n", sps->offset_for_non_ref_pic);
  printf("offset_for_top_to_bottom_field: %d\n", sps->offset_for_top_to_bottom_field);

  printf("num_ref_frames_in_pic_order_cnt_cycle: %u\n", sps->num_ref_frames_in_pic_order_cnt_cycle);

  for(u32 i = 0; i < sps->num_ref_frames_in_pic_order_cnt_cycle && i < 256; ++i)
  {
    printf("offset_for_ref_frame[%u]: %d\n", i, sps->offset_for_ref_frame[i]);
  }

  printf("max_num_ref_frames: %u\n", sps->max_num_ref_frames);
  printf("gaps_in_frame_num_value_allowed_flag: %u\n", sps->gaps_in_frame_num_value_allowed_flag);

  printf("pic_width_in_mbs_minus1: %u\n", sps->pic_width_in_mbs_minus1);
  printf("pic_height_in_map_units_minus1: %u\n", sps->pic_height_in_map_units_minus1);

  printf("frame_mbs_only_flag: %u\n", sps->frame_mbs_only_flag);
  printf("mb_adaptive_frame_field_flag: %u\n", sps->mb_adaptive_frame_field_flag);
  printf("direct_8x8_inference_flag: %u\n", sps->direct_8x8_inference_flag);

  printf("frame_cropping_flag: %u\n", sps->frame_cropping_flag);
  printf("frame_crop_left_offset: %u\n", sps->frame_crop_left_offset);
  printf("frame_crop_right_offset: %u\n", sps->frame_crop_right_offset);
  printf("frame_crop_top_offset: %u\n", sps->frame_crop_top_offset);
  printf("frame_crop_bottom_offset: %u\n", sps->frame_crop_bottom_offset);

  printf("vui_parameters_present_flag: %u\n", sps->vui_parameters_present_flag);
  printf("vui_present: %u\n", sps->vui_present);

  if(sps->vui_present)
    h264_vui_dump(&sps->vui);

  printf("==============================\n");
}

static inline void h264_pps_dump(const struct h264_picture_parameter_set* pps)
{
  printf("========== H264 PPS ==========\n");

  printf("pic_parameter_set_id: %u\n", pps->pic_parameter_set_id);
  printf("seq_parameter_set_id: %u\n", pps->seq_parameter_set_id);

  printf("entropy_coding_mode_flag: %u\n", pps->entropy_coding_mode_flag);
  printf("bottom_field_pic_order_in_frame_present_flag: %u\n", pps->bottom_field_pic_order_in_frame_present_flag);

  printf("num_slice_groups_minus1: %u\n", pps->num_slice_groups_minus1);
  printf("pic_size_in_map_units_minus1: %u\n", pps->pic_size_in_map_units_minus1);

  printf("num_ref_idx_l0_default_active_minus1: %u\n", pps->num_ref_idx_l0_default_active_minus1);
  printf("num_ref_idx_l1_default_active_minus1: %u\n", pps->num_ref_idx_l1_default_active_minus1);

  printf("weighted_pred_flag: %u\n", pps->weighted_pred_flag);
  printf("weighted_bipred_idc: %u\n", pps->weighted_bipred_idc);

  printf("pic_init_qp_minus26: %d\n", pps->pic_init_qp_minus26);
  printf("pic_init_qs_minus26: %d\n", pps->pic_init_qs_minus26);
  printf("chroma_qp_index_offset: %d\n", pps->chroma_qp_index_offset);

  printf("deblocking_filter_control_present_flag: %u\n", pps->deblocking_filter_control_present_flag);

  printf("constrained_intra_pred_flag: %u\n", pps->constrained_intra_pred_flag);
  printf("redundant_pic_cnt_present_flag: %u\n", pps->redundant_pic_cnt_present_flag);

  printf("transform_8x8_mode_flag: %u\n", pps->transform_8x8_mode_flag);
  printf("second_chroma_qp_index_offset: %d\n", pps->second_chroma_qp_index_offset);

  for(int i = 0; i < 12; ++i)
  {
    printf("pic_scaling_list_present_flag[%d]: %u\n", i, pps->pic_scaling_list_present_flag[i]);
  }

  for(int i = 0; i < 6; ++i)
  {
    if(!pps->pic_scaling_list_present_flag[i])
      continue;

    printf("use_default_scaling_matrix_4x4_flag[%d]: %u\n", i, pps->use_default_scaling_matrix_4x4_flag[i]);

    printf("scaling_list4x4[%d]:\n", i);

    for(int j = 0; j < 16; ++j)
    {
      printf("%3u ", pps->scaling_list4x4[i][j]);

      if((j + 1) % 4 == 0)
        printf("\n");
    }
  }

  for(int i = 0; i < 6; ++i)
  {
    if(!pps->pic_scaling_list_present_flag[i + 6])
      continue;

    printf("use_default_scaling_matrix_8x8_flag[%d]: %u\n", i, pps->use_default_scaling_matrix_8x8_flag[i]);

    printf("scaling_list8x8[%d]:\n", i);

    for(int j = 0; j < 64; ++j)
    {
      printf("%3u ", pps->scaling_list8x8[i][j]);

      if((j + 1) % 8 == 0)
        printf("\n");
    }
  }

  printf("==============================\n");
}

static inline void h264_slice_header_dump(const struct h264_slice_header* slice_hdr)
{
  printf("\n========== H264 Slice Header ==========\n");

#define DUMP_U(field) printf("  %-40s : %u\n", #field, (unsigned)slice_hdr->field)
#define DUMP_I(field) printf("  %-40s : %d\n", #field, (int)slice_hdr->field)

  DUMP_U(first_mb_in_slice);
  DUMP_U(slice_type);
  DUMP_U(pic_parameter_set_id);
  DUMP_U(color_plane_id);
  DUMP_U(frame_num);
  DUMP_U(field_pic_flag);
  DUMP_U(bottom_field_flag);
  DUMP_U(idr_pic_id);
  DUMP_U(pic_order_cnt_lsb);
  DUMP_I(delta_pic_order_cnt_bottom);

  printf("  %-40s : [%d, %d]\n", "delta_pic_order_cnt", slice_hdr->delta_pic_order_cnt[0], slice_hdr->delta_pic_order_cnt[1]);

  DUMP_U(redundant_pic_cnt);
  DUMP_U(direct_spatial_mv_pred_flag);
  DUMP_U(num_ref_idx_active_override_flag);
  DUMP_U(num_ref_idx_l0_active_minus1);
  DUMP_U(num_ref_idx_l1_active_minus1);
  DUMP_U(cabac_init_idc);
  DUMP_I(slice_qp_delta);
  DUMP_U(sp_for_switch_flag);
  DUMP_I(slice_qs_delta);
  DUMP_U(disable_deblocking_filter_idc);
  DUMP_I(slice_alpha_c0_offset_div2);
  DUMP_I(slice_beta_offset_div2);
  DUMP_U(slice_group_change_cycle);
  DUMP_U(ref_pic_list_modification_flag_l0);
  DUMP_U(ref_pic_list_modification_flag_l1);
  DUMP_U(modification_of_pic_nums_idc);

#undef DUMP_U
#undef DUMP_I

  /* Prediction weight table */
  const struct h264_pred_weight_table* const wt = &slice_hdr->pred_weight_table;

  printf("\n---------- Prediction Weight Table ----------\n");

  printf("  %-40s : %u\n", "luma_log2_weight_denom", wt->luma_log2_weight_denom);

  printf("  %-40s : %u\n", "chroma_log2_weight_denom", wt->chroma_log2_weight_denom);

#define DUMP_WEIGHT_LIST(list)                                                                                         \
  do                                                                                                                   \
  {                                                                                                                    \
    printf("\n  Reference picture list " #list "\n");                                                                  \
    for(u32 i = 0; i <= slice_hdr->num_ref_idx_##list##_active_minus1; ++i)                                            \
    {                                                                                                                  \
      printf("    Reference [%u]\n", i);                                                                               \
      printf("      luma_weight_flag   : %u\n", wt->luma_weight_##list##_flag[i]);                                     \
      printf("      luma_weight        : %d\n", wt->luma_weight_##list[i]);                                            \
      printf("      luma_offset        : %d\n", wt->luma_offset_##list[i]);                                            \
      printf("      chroma_weight_flag : %u\n", wt->chroma_weight_##list##_flag[i]);                                   \
      printf("      chroma_weight      : [%d, %d]\n", wt->chroma_weight_##list[i][0], wt->chroma_weight_##list[i][1]); \
      printf("      chroma_offset      : [%d, %d]\n", wt->chroma_offset_##list[i][0], wt->chroma_offset_##list[i][1]); \
    }                                                                                                                  \
  } while(0)

  const u32 slice_type = slice_hdr->slice_type % 5;

  if(slice_type == 0 || slice_type == 1 || slice_type == 3)
    DUMP_WEIGHT_LIST(l0);

  if(slice_type == 1)
    DUMP_WEIGHT_LIST(l1);

#undef DUMP_WEIGHT_LIST

  /* Decoded reference picture marking */
  const struct h264_dec_ref_pic_marking* const marking = &slice_hdr->dec_ref_pic_marking;

  printf("\n---------- Decoded Reference Picture Marking ----------\n");

  printf("  %-40s : %u\n", "mmco_count", marking->mmco_count);

  for(u32 i = 0; i < marking->mmco_count; ++i)
  {
    const h264_mmco* const mmco = &marking->mmco[i];
    const u32              op   = mmco->memory_management_control_operation;

    printf("\n  MMCO [%u]\n", i);
    printf("    %-38s : %u\n", "memory_management_control_operation", op);

    if(op == 1 || op == 3)
      printf("    %-38s : %u\n", "difference_of_pic_nums_minus1", mmco->difference_of_pic_nums_minus1);

    if(op == 2)
      printf("    %-38s : %u\n", "long_term_pic_num", mmco->long_term_pic_num);

    if(op == 3 || op == 6)
      printf("    %-38s : %u\n", "long_term_frame_idx", mmco->long_term_frame_idx);

    if(op == 4)
      printf("    %-38s : %u\n", "max_long_term_frame_idx_plus1", mmco->max_long_term_frame_idx_plus1);
  }

  printf("\n===============================================\n");
}

// returns zero when failed otherwise returns number of bytes copied into dst
static inline usize nal_to_rbsp_scalar(u8* dst, const u8* src, usize len)
{
  if(len == 0 || dst == nullptr || src == nullptr)
    return 0;
  /*
      0  1  2  3  4  5  6  7  8  9  10  11  12  13  14  15  16
      0h 0h 33 4d 5A 00 00 03 01 0h 0h  0f  00  00  03  02  0H
      |__________________|  n |__________________|   n  |____|
          copy these          ^  copy these             ^ copy these
                               src after 1 run           src after sec run

     [0............6] [7] [8............13] [14] [15.............16]
        COPY         SKIP      COPY         SKIP       COPY
     */
  usize zeros         = 0;
  usize bytes_written = 0;

  for(usize i = 0; i < len; ++i)
  {
    if(zeros == 0x02 && src[i] == 0x03 && i < (len - 1) && src[i + 1] <= 0x03)
    {
      __builtin_memcpy(dst, src, i);
      dst += i;
      bytes_written += i;
      src += (i + 1);
      len -= (i + 1);
      zeros = 0;
      i     = 0;
    }

    if(src[i] == 0)
      ++zeros;
    else
      zeros = 0;
  }

  // copy the remaining bytes when loop finishes without encountering another EBP
  if(len > 0)
  {
    __builtin_memcpy(dst, src, len);
    bytes_written += len;
  }

  return bytes_written;
}

[[clang::unavailable("WIP")]] static inline void nal_to_rbsp_avx2(u8* dst, const u8* src, usize len)
{
  // somewhere in the src there is a pattern 00 00 03 0x
  // i have to find that and remove it, it follows after two zeros as you can see
  // examples:
  // RBSP:  00 00 01
  // EBSP:  00 00 03 01
  // RBSP:  00 00 00
  // EBSP:  00 00 03 00
  // condition curr = 0x03, prev_1 = 0x00, prev_2 = 0x00, curr+1 <= 0x03
  // what is my job ?
  // find the pattern 00 00 and if there is 03 after that strip that
  // and copy it to src and return
  // but i wanna do it using avx2
  // so its like this
  // compare current against 0x03   -> mask a
  // compare prev_1 against 0x00    -> mask b
  // compare prev_2 against 0x00    -> mask c

  // (todo): what if src len < 32
  // loads src into 256-bits ymm register unaligned
  // (todo): see if we can use aligned by first checking src % 32 == 0 since avx2 needs 32-byte
  // alignment
  __m256i src_v = _mm256_loadu_si256((const __m256i*)src);
  // Broadcast 8-bit integer 0x03 to all elements of output
  // compares src_v and 0x03 for equality
  __m256i cmp = _mm256_cmpeq_epi8(src_v, _mm256_set1_epi8(0x03));
  // 0xFF corresponding byte matched, 0x00 corresponding byte didn't matched
  u32 m03 = (u32)_mm256_movemask_epi8(cmp);
  // set all bits in ymm register to 0
  // compares src_v and 0x00 for equality
  // _mm256_movemask_epi8 extracts the MSB bit 7 of each byte in 256-bit vector and
  // pack the bits into u32 are we not lossing the info ? no because when compare success
  // it stores FF which is 0b11111111 in binary and if compare fails it stores 0b00000000
  // so every success byte MSB will be 1
  u32 mz = (u32)_mm256_movemask_epi8(_mm256_cmpeq_epi8(src_v, _mm256_setzero_si256()));
  // src[i] == 00 AND src[i + 1] == 00 AND src[i + 2] == 03
  u32 candidates = mz & (mz >> 1) & (m03 >> 2);

  // why 0xFC because we wanna compare our src_v with <= 0x03 and there is one pattern
  // for byte 00 to 03 upper 6-bits are set to 0 for 04 bit 6 is set to 1
  // and 0xFC in binary is 11111100 so if we AND a byte with 0xFC this will happen
  // 0x00 & 0xFC = 00, 0x01 & 0xFC = 00, 0x02 & 0xFC = 0x00, 0x03 & 0xFC = 00, 0x04 & 0xFC = 0x04
  // because as we know AND needs 1, 1 in both value to produce 1
  // gt3 contains 0x00 if original byte was <= 0x03
  // A nonzero value if origninal byte was > 0x03
  __m256i gt3 = _mm256_and_si256(src_v, _mm256_set1_epi8(0xFC));
  // compare each byte in in gt3 against zero the result will be
  // if original byte <= 0x03 => 0xFF
  // if original byte > 0x03  => 0x00
  __m256i gt3_cmp = _mm256_cmpeq_epi8(gt3, _mm256_setzero_si256());
  // 1 if src[i] <= 0x03, 0 if src[i] > 0x03
  u32 mle3 = (u32)_mm256_movemask_epi8(gt3_cmp);

  u32 valid = candidates & (mle3 >> 3);
  // actual bytes to remove
  u32 remove_mask = valid << 2;

  u32 keep_mask = ~remove_mask;
  // casting u32 to u16 discards upper 16 bits so we don't need mask
  u16 keep_lo = (u16)keep_mask;
  // same here we shift by 16 so bit 31 becomes bit 16 and cast to u16 to keep lower 16-bits
  u16 keep_hi = (u16)(keep_mask >> 16);

  u8 arr[32];
  // why 0x80 because when VPSHUFB encounters a control byte with bit 7 set, it writes
  // ox00 into corresponding destination byte we need this for remaining uninitialized
  // elements of arr
  __builtin_memset(arr, 0x80, sizeof arr);

  u32 n_lo = 0;
  u32 n_hi = 0;

  while(keep_lo != 0)
  {
    u32 i       = stdc_trailing_zeros(keep_lo);
    arr[n_lo++] = (u8)i;
    // clears the lowest set bit
    keep_lo &= (keep_lo - 1);
  }

  while(keep_hi != 0)
  {
    u32 i            = stdc_trailing_zeros(keep_hi);
    arr[16 + n_hi++] = (u8)i;
    // clears the lowest set bit
    keep_hi &= (keep_hi - 1);
  }

  __m256i control_v   = _mm256_loadu_si256((const __m256i*)arr);
  __m256i compacted_v = _mm256_shuffle_epi8(src_v, control_v);

  __m128i lo = _mm256_castsi256_si128(compacted_v);
  __m128i hi = _mm256_extracti128_si256(compacted_v, 1);

  _mm_storeu_si128((__m128i_u*)dst, lo);
  _mm_storeu_si128((__m128i_u*)((dst + n_lo)), hi);

  src += 32;
  dst += n_lo + n_hi;
}

static inline bool more_rbsp_data(const bitreader* br)
{
  /*
     - If there is no more data in the RBSP, the return value of more_rbsp_data( ) is equal to
       FALSE.
     - Otherwise, the RBSP data is searched for the last (least significant, right-most) bit equal
     to 1 that is present in the RBSP. Given the position of this bit, which is the first bit
     (rbsp_stop_one_bit) of the rbsp_trailing_bits( ) syntax structure, the following applies:

     - If there is more data in an RBSP before the rbsp_trailing_bits( ) syntax structure, the
     return value of more_rbsp_data( ) is equal to TRUE.

     - Otherwise, the return value of more_rbsp_data( ) is equal to FALSE.
     */

  usize    last  = (br->size_bits >> 3) - 1;
  unsigned zeros = __builtin_ctz((unsigned)br->data[last]);

  return br->pos < br->size_bits - zeros - 1;
}

sz_no_discard h264_pps_result h264_parse_pps(sz_span data, const struct h264_sequence_parameter_set sps_table[32])
{
  struct h264_picture_parameter_set pps = {};

  u8 rbsp_data[data.len + 7] = {};

  usize rbsp_len = nal_to_rbsp_scalar(rbsp_data, data.ptr, data.len);

  if(unlikely(rbsp_len == 0))
    return sz_err(h264_pps_result, SZ_H264_INTERNAL_ERROR); /* (todo): add nal_to_rbsp error */

  bitreader br;
  br_init(&br, rbsp_data, rbsp_len);

#define ue_s() read_ue_s(&br)
#define se_s() read_se_s(&br)
#define u_s(n) read_u(&br, n)

  pps.pic_parameter_set_id = ue_s();
  pps.seq_parameter_set_id = ue_s();

  if(unlikely(pps.pic_parameter_set_id > 255 || pps.seq_parameter_set_id > 31))
    return sz_err(h264_pps_result, SZ_H264_INVALID_SYNTAX);

  pps.entropy_coding_mode_flag                     = u_s(1);
  pps.bottom_field_pic_order_in_frame_present_flag = u_s(1);
  pps.num_slice_groups_minus1                      = ue_s();

  // we don't support FMO
  if(pps.num_slice_groups_minus1 != 0)
    return sz_err(h264_pps_result, SZ_H264_UNSUPPORTED_FMO);

  if(unlikely(pps.num_slice_groups_minus1 > 7))
    return sz_err(h264_pps_result, SZ_H264_ERR_OUT_OF_RANGE);

  const struct h264_sequence_parameter_set* sps = &sps_table[pps.seq_parameter_set_id];

  if(unlikely((pps.num_ref_idx_l0_default_active_minus1 = ue_s()) > 31 || (pps.num_ref_idx_l1_default_active_minus1 = ue_s()) > 31))
    return sz_err(h264_pps_result, SZ_H264_INVALID_SYNTAX);

  pps.weighted_pred_flag = u_s(1);

  if(unlikely((pps.weighted_bipred_idc = u_s(2)) > 2))
    return sz_err(h264_pps_result, SZ_H264_INVALID_SYNTAX);

  pps.pic_init_qp_minus26 = se_s();

  if(unlikely(pps.pic_init_qp_minus26 < -(26 + sps->qp_bd_offset_y) || pps.pic_init_qp_minus26 > 25))
    return sz_err(h264_pps_result, SZ_H264_ERR_OUT_OF_RANGE);

  pps.pic_init_qs_minus26 = se_s();

  if(unlikely(pps.pic_init_qs_minus26 < -26 || pps.pic_init_qs_minus26 > 25))
    return sz_err(h264_pps_result, SZ_H264_ERR_OUT_OF_RANGE);

  pps.chroma_qp_index_offset = se_s();

  if(unlikely(pps.chroma_qp_index_offset < -12 || pps.chroma_qp_index_offset > 12))
    return sz_err(h264_pps_result, SZ_H264_ERR_OUT_OF_RANGE);

  pps.deblocking_filter_control_present_flag = u_s(1);
  pps.constrained_intra_pred_flag            = u_s(1);
  pps.redundant_pic_cnt_present_flag         = u_s(1);

  if(more_rbsp_data(&br))
  {
    pps.transform_8x8_mode_flag         = u_s(1);
    pps.pic_scaling_matrix_present_flag = u_s(1);

    if(pps.pic_scaling_matrix_present_flag)
    {
      for(u8 i = 0; i < 6 + ((sps->chroma_format_idc != 3) ? 2 : 6) * pps.transform_8x8_mode_flag; i++)
      {
        pps.pic_scaling_list_present_flag[i] = u_s(1);

        if(pps.pic_scaling_list_present_flag[i])
        {
          if(i < 6)
            pps.use_default_scaling_matrix_4x4_flag[i] = scaling_list(&br, pps.scaling_list4x4[i], 16);
          else
            pps.use_default_scaling_matrix_8x8_flag[i - 6] = scaling_list(&br, pps.scaling_list4x4[i - 6], 64);
        }  // <- if pps.pic_scaling_list_present_flag[i]
      }  // <- for loop
    }  // <- if pps.pic_scaling_matrix_present_flag

    pps.second_chroma_qp_index_offset = se_s();

    if(unlikely(pps.second_chroma_qp_index_offset < -12 || pps.second_chroma_qp_index_offset > 12))
      return sz_err(h264_pps_result, SZ_H264_ERR_OUT_OF_RANGE);
    else
      pps.second_chroma_qp_index_offset = pps.chroma_qp_index_offset;
  }  // <- more_rbsp_data(&br)

  //(todo): rbsp_trailing_bits()

  if(br.err)
    return sz_err(h264_pps_result, SZ_H264_ERR_TRUNCATED);

#undef ue_s
#undef se_s
#undef u_s

  return sz_ok(h264_pps_result, pps);
}

static inline h264_result ref_pic_list_mvc_modification(bitreader* br, struct h264_slice_header* slice_hdr)
{
#define ue_s() read_ue_s(br)
#define u_s(n) read_u(br, n)

  if(slice_hdr->slice_type % 5 != 2 && slice_hdr->slice_type % 5 != 4)
  {
    slice_hdr->ref_pic_list_modification_flag_l0 = u_s(1);
    if(slice_hdr->ref_pic_list_modification_flag_l0)
    {
      while((slice_hdr->modification_of_pic_nums_idc = ue_s()) != 3)
      {
        /* just advancing the cursor I do not need this for vulkan video
           (notes): refer to ref_pic_list_mvc_modification in Annex G when I need this
        */
        switch(slice_hdr->modification_of_pic_nums_idc)
        {
          case 0:
          case 1:
          case 2:
          case 4:
          case 5:
            /* (todo): store abs_diff_view_idx_minus1 if we support MVC in future */
            (void)ue_s();
            break;

          default:
            return SZ_H264_INVALID_SYNTAX;
        }
      } /* <- while loop */
    } /* <- if (ref_pic_list_modification_flag_l0) */
  } /* <- if slice_type... */

  if(slice_hdr->slice_type % 5 == 1)
  {
    slice_hdr->ref_pic_list_modification_flag_l1 = u_s(1);

    if(slice_hdr->ref_pic_list_modification_flag_l1)
    {
      while((slice_hdr->modification_of_pic_nums_idc = ue_s()) != 3)
      {
        switch(slice_hdr->modification_of_pic_nums_idc)
        {
          case 0:
          case 1:
          case 2:
          case 4:
          case 5:
            (void)ue_s();
            break;

          default:
            return SZ_H264_INVALID_SYNTAX;
        }
      }
    }
  }

#undef ue_s
#undef u_s

  return SZ_H264_OK;
}

static inline h264_result ref_pic_list_modification(bitreader* br, struct h264_slice_header* slice_hdr)
{
#define ue_s() read_ue_s(br)
#define u_s(n) read_u(br, n)

  if(slice_hdr->slice_type % 5 != 2 && slice_hdr->slice_type % 5 != 4)
  {
    slice_hdr->ref_pic_list_modification_flag_l0 = u_s(1);
    if(slice_hdr->ref_pic_list_modification_flag_l0)
    {
      while((slice_hdr->modification_of_pic_nums_idc = ue_s()) != 3)
      {
        /* just advancing the cursor I do not need this for vulkan video
         (notes): refer to ref_pic_list_mvc_modification in Annex G when I need this
        */
        switch(slice_hdr->modification_of_pic_nums_idc)
        {
          case 0:
          case 1:
          case 2:
            /* (todo): store abs_diff_view_idx_minus1 if we support MVC in future */
            (void)ue_s();
            break;

          default:
            return SZ_H264_INVALID_SYNTAX;
        }
      } /* <- while loop */
    } /* <- if (ref_pic_list_modification_flag_l0) */
  } /* <- if slice_type... */

  if(slice_hdr->slice_type % 5 == 1)
  {
    slice_hdr->ref_pic_list_modification_flag_l1 = u_s(1);

    if(slice_hdr->ref_pic_list_modification_flag_l1)
    {
      while((slice_hdr->modification_of_pic_nums_idc = ue_s()) != 3)
      {
        switch(slice_hdr->modification_of_pic_nums_idc)
        {
          case 0:
          case 1:
          case 2:
            (void)ue_s();
            break;

          default:
            return SZ_H264_INVALID_SYNTAX;
        }
      }
    }
  }

#undef ue_s
#undef u_s

  return SZ_H264_OK;
}

sz_no_discard static inline h264_result pred_weight_table(bitreader* br,
    const struct h264_sequence_parameter_set*                        sps,
    struct h264_slice_header*                                        slice_hdr)
{
#define ue_s() read_ue_s(br)
#define se_s() read_se_s(br)
#define u_s(n) read_u(br, n)

  struct h264_pred_weight_table* const weight_table = &slice_hdr->pred_weight_table;
  weight_table->luma_log2_weight_denom              = ue_s();

  if(unlikely(weight_table->luma_log2_weight_denom < 0 || weight_table->luma_log2_weight_denom > 7))
    return SZ_H264_ERR_OUT_OF_RANGE;

  const u8 chroma_array_type = sps->separate_colour_plane_flag ? 0 : sps->chroma_format_idc;

  if(chroma_array_type != 0)
  {
    weight_table->chroma_log2_weight_denom = ue_s();

    if(unlikely(weight_table->chroma_log2_weight_denom < 0 || weight_table->chroma_log2_weight_denom > 7))
      return SZ_H264_ERR_OUT_OF_RANGE;
  }

  for(u32 i = 0; i <= slice_hdr->num_ref_idx_l0_active_minus1; ++i)
  {
    weight_table->luma_weight_l0_flag[i] = u_s(1);
    if(weight_table->luma_weight_l0_flag[i])
    {
      weight_table->luma_weight_l0[i] = se_s();
      weight_table->luma_offset_l0[i] = se_s();

      if(weight_table->luma_weight_l0[i] < -128 || weight_table->luma_weight_l0[i] > 127
          || weight_table->luma_offset_l0[i] < -128 || weight_table->luma_offset_l0[i] > 127)
        return SZ_H264_ERR_OUT_OF_RANGE;
    }
    else
    {
      weight_table->luma_weight_l0[i] = (1 << weight_table->luma_log2_weight_denom);
      weight_table->luma_offset_l0[i] = 0;
    }

    if(chroma_array_type != 0)
    {
      weight_table->chroma_weight_l0_flag[i] = u_s(1);
      if(weight_table->chroma_weight_l0_flag[i])
      {
        for(u8 j = 0; j < 2; ++j)
        {
          weight_table->chroma_weight_l0[i][j] = se_s();
          weight_table->chroma_offset_l0[i][j] = se_s();

          if(weight_table->chroma_weight_l0[i][j] < -128 || weight_table->chroma_weight_l0[i][j] > 127
              || weight_table->chroma_offset_l0[i][j] < -128 || weight_table->chroma_offset_l0[i][j] > 127)
            return SZ_H264_ERR_OUT_OF_RANGE;
        }
      }
      else
      {
        for(u8 j = 0; j < 2; ++j)
        {
          weight_table->chroma_weight_l0[i][j] = 1 << weight_table->chroma_log2_weight_denom;

          weight_table->chroma_offset_l0[i][j] = 0;
        } /* <- for (u8 j = 0) */
      } /* else */
    } /* <- if chroma_array_type */
  } /* <- for loop */

  if(slice_hdr->slice_type % 5 == 1)
  {
    for(u32 i = 0; i <= slice_hdr->num_ref_idx_l1_active_minus1; ++i)
    {
      weight_table->luma_weight_l1_flag[i] = u_s(1);

      if(weight_table->luma_weight_l1_flag[i])
      {
        weight_table->luma_weight_l1[i] = se_s();
        weight_table->luma_offset_l1[i] = se_s();

        if(weight_table->luma_weight_l1[i] < -128 || weight_table->luma_weight_l1[i] > 127
            || weight_table->luma_offset_l1[i] < -128 || weight_table->luma_offset_l1[i] > 127)
          return SZ_H264_ERR_OUT_OF_RANGE;
      }
      else
      {
        weight_table->luma_weight_l1[i] = 1 << weight_table->luma_log2_weight_denom;

        weight_table->luma_offset_l1[i] = 0;
      }

      if(chroma_array_type != 0)
      {
        weight_table->chroma_weight_l1_flag[i] = u_s(1);

        if(weight_table->chroma_weight_l1_flag[i])
        {
          for(u8 j = 0; j < 2; ++j)
          {
            weight_table->chroma_weight_l1[i][j] = se_s();
            weight_table->chroma_offset_l1[i][j] = se_s();

            if(weight_table->chroma_weight_l1[i][j] < -128 || weight_table->chroma_weight_l1[i][j] > 127
                || weight_table->chroma_offset_l1[i][j] < -128 || weight_table->chroma_offset_l1[i][j] > 127)
              return SZ_H264_ERR_OUT_OF_RANGE;
          }
        }
        else
        {
          for(u8 j = 0; j < 2; ++j)
          {
            weight_table->chroma_weight_l1[i][j] = 1 << weight_table->chroma_log2_weight_denom;

            weight_table->chroma_offset_l1[i][j] = 0;
          }
        }
      }
    }
  }

#undef ue_s
#undef se_s
#undef u_s

  return SZ_H264_OK;
}

sz_no_discard static inline h264_result dec_ref_pic_marking(bitreader* br,
    const u8                                                           idr_pic_flag,
    const struct h264_sequence_parameter_set*                          sps,
    struct h264_slice_header*                                          slice_hdr)
{
#define ue_s() read_ue_s(br)
#define u_s(n) read_u(br, n)

  struct h264_dec_ref_pic_marking* const pic_marking = &slice_hdr->dec_ref_pic_marking;

  if(idr_pic_flag)
  {
    pic_marking->no_output_of_prior_pics_flag = u_s(1);

    if(sps->max_num_ref_frames == 0 && (pic_marking->long_term_reference_flag = u_s(1)) != 0)
      return SZ_H264_INVALID_SYNTAX;
  }
  else
  {
    pic_marking->adaptive_ref_pic_marking_mode_flag = u_s(1);

    if(pic_marking->adaptive_ref_pic_marking_mode_flag)
    {
      pic_marking->mmco_count = 0;
      u32 op;

      while((op = ue_s()) != 0)
      {
        if(pic_marking->mmco_count >= H264_MAX_MMCO_COUNT)
          return SZ_H264_ERR_OUT_OF_RANGE;

        h264_mmco* const mmco = &pic_marking->mmco[pic_marking->mmco_count];

        mmco->memory_management_control_operation = op;

        if(mmco->memory_management_control_operation == 1 || mmco->memory_management_control_operation == 3)
          mmco->difference_of_pic_nums_minus1 = ue_s();

        if(mmco->memory_management_control_operation == 2)
          mmco->long_term_pic_num = ue_s();

        /* (todo): When the associated memory_management_control_operation is processed by the decoding
        process, the value of long_term_frame_idx shall be in the range of 0 to MaxLongTermFrameIdx, inclusive. */
        if(mmco->memory_management_control_operation == 3 || mmco->memory_management_control_operation == 6)
          mmco->long_term_frame_idx = ue_s();

        if(mmco->memory_management_control_operation == 4)
        {
          mmco->max_long_term_frame_idx_plus1 = ue_s();
          if(unlikely(mmco->max_long_term_frame_idx_plus1 < 0 || mmco->max_long_term_frame_idx_plus1 > sps->max_num_ref_frames))
            return SZ_H264_ERR_OUT_OF_RANGE;
        }

        ++pic_marking->mmco_count;
      }
    }
  }

#undef ue_s
#undef u_s

  return SZ_H264_OK;
}

sz_no_discard h264_slice_result h264_parse_slice(sz_span data,
    const struct h264_sequence_parameter_set             sps_table[32],
    const struct h264_picture_parameter_set              pps_table[256],
    const u8                                             nal_unit_type,
    const u8                                             nal_ref_idc)
{
  u8          rbsp_data[data.len] = {};
  const usize rbsp_len            = nal_to_rbsp_scalar(rbsp_data, data.ptr, data.len);

  if(unlikely(rbsp_len == 0))
    return sz_err(h264_slice_result, SZ_H264_INTERNAL_ERROR);

  sz_span rbsp = sz_span_make(rbsp_data, rbsp_len);

  bitreader br;
  br_init(&br, rbsp.ptr, rbsp.len);

#define ue_s() read_ue_s(&br)
#define se_s() read_se_s(&br)
#define u_s(n) read_u(&br, n)

  const u8 idr_pic_flag = nal_unit_type == 5;

  struct h264_slice_header slice_hdr = {};
  slice_hdr.first_mb_in_slice        = ue_s();
  slice_hdr.slice_type               = ue_s();
  slice_hdr.pic_parameter_set_id     = ue_s();

  if(unlikely(slice_hdr.pic_parameter_set_id > 255))
    return sz_err(h264_slice_result, SZ_H264_ERR_OUT_OF_RANGE);

  if(unlikely(slice_hdr.slice_type > 9))
    return sz_err(h264_slice_result, SZ_H264_INTERNAL_ERROR);

  const struct h264_picture_parameter_set*  pps = &pps_table[slice_hdr.pic_parameter_set_id];
  const struct h264_sequence_parameter_set* sps = &sps_table[pps->seq_parameter_set_id];

  const u32 slice_type = slice_hdr.slice_type % 5;

  if(unlikely((nal_unit_type == 5 || sps->max_num_ref_frames == 0) && (slice_type != H264_SLICE_I && slice_type != H264_SLICE_SI)))
    return sz_err(h264_slice_result, SZ_H264_INVALID_SYNTAX);

  if(sps->separate_colour_plane_flag == 1)
  {
    if(unlikely((slice_hdr.color_plane_id = u_s(2)) > 2))
      return sz_err(h264_slice_result, SZ_H264_ERR_OUT_OF_RANGE);
  }

  slice_hdr.frame_num = u_s(sps->log2_max_frame_num_minus4 + 4);

  if(!sps->frame_mbs_only_flag)
  {
    slice_hdr.field_pic_flag = u_s(1);
    if(slice_hdr.field_pic_flag)
      slice_hdr.bottom_field_flag = u_s(1);
  }

  if(idr_pic_flag)
  {
    /* (note): The values of idr_pic_id in all the slices of an IDR picture shall remain unchanged.
      When two consecutive access units in decoding order are both IDR access units,
      the value of idr_pic_id in the slices of the first such IDR access unit shall differ from
      the idr_pic_id in the second such IDR access unit */
    if(unlikely((slice_hdr.idr_pic_id = ue_s()) > UINT16_MAX))
      return sz_err(h264_slice_result, SZ_H264_ERR_OUT_OF_RANGE);
  }

  if(sps->pic_order_cnt_type == 0)
  {
    slice_hdr.pic_order_cnt_lsb = u_s(sps->log2_max_pic_order_cnt_lsb_minus4 + 4);

    if(unlikely(slice_hdr.pic_order_cnt_lsb < 0 || slice_hdr.pic_order_cnt_lsb > (sps->max_pic_order_cnt_lsb - 1)))
      return sz_err(h264_slice_result, SZ_H264_ERR_OUT_OF_RANGE);

    if(pps->bottom_field_pic_order_in_frame_present_flag && !slice_hdr.field_pic_flag)
    {
      /* (todo): If the current picture includes a memory_management_control_operation equal to 5, the value of
        delta_pic_order_cnt_bottom shall be in the range of ( 1 − MaxPicOrderCntLsb ) to 2^31 − 1, inclusive.

        – Otherwise (the current picture does not include a memory_management_control_operation equal to 5), the value of
        delta_pic_order_cnt_bottom shall be in the range of −2^31 + 1 to 2^31 − 1, inclusive */
      slice_hdr.delta_pic_order_cnt_bottom = se_s();
    }
  }

  if(sps->pic_order_cnt_type == 1 && !sps->delta_pic_order_always_zero_flag)
  {
    if(unlikely((slice_hdr.delta_pic_order_cnt[0] = se_s()) == INT32_MIN))
      return sz_err(h264_slice_result, SZ_H264_ERR_OUT_OF_RANGE);

    if(pps->bottom_field_pic_order_in_frame_present_flag && !slice_hdr.field_pic_flag)
    {
      if(unlikely((slice_hdr.delta_pic_order_cnt[1] = se_s()) == INT32_MIN))
        return sz_err(h264_slice_result, SZ_H264_ERR_OUT_OF_RANGE);
    }
  }

  if(pps->redundant_pic_cnt_present_flag)
  {
    /* we don't support redundant coded pictures. */
    if((slice_hdr.redundant_pic_cnt = ue_s()) != 0)
      return sz_err(h264_slice_result, SZ_H264_UNSUPPORTED_FEATURE);
  }

  if(slice_type == H264_SLICE_B)
    slice_hdr.direct_spatial_mv_pred_flag = u_s(1);

  if(slice_type == H264_SLICE_P || slice_type == H264_SLICE_SP || slice_type == H264_SLICE_B)
  {
    slice_hdr.num_ref_idx_l0_active_minus1 = pps->num_ref_idx_l0_default_active_minus1;

    if(slice_type == H264_SLICE_B)
      slice_hdr.num_ref_idx_l1_active_minus1 = pps->num_ref_idx_l1_default_active_minus1;

    slice_hdr.num_ref_idx_active_override_flag = u_s(1);

    if(slice_hdr.num_ref_idx_active_override_flag)
    {
      slice_hdr.num_ref_idx_l0_active_minus1 = ue_s();

      if(slice_type == H264_SLICE_B)
        slice_hdr.num_ref_idx_l1_active_minus1 = ue_s();
    }
  }

  if(slice_hdr.num_ref_idx_l0_active_minus1 > 31 || slice_hdr.num_ref_idx_l1_active_minus1 > 31)
    return sz_err(h264_slice_result, SZ_H264_INVALID_SYNTAX);

  if(nal_unit_type == 20 || nal_unit_type == 21)
  {
    if(ref_pic_list_mvc_modification(&br, &slice_hdr) != SZ_H264_OK)
      return sz_err(h264_slice_result, SZ_H264_INVALID_SYNTAX);
  }
  else
  {
    if(ref_pic_list_modification(&br, &slice_hdr) != SZ_H264_OK)
      return sz_err(h264_slice_result, SZ_H264_INVALID_SYNTAX);
  }

  if((pps->weighted_pred_flag && (slice_type == H264_SLICE_P || slice_type == H264_SLICE_SP))
      || (pps->weighted_bipred_idc == 1 && slice_type == H264_SLICE_B))
  {
    const h264_result result = pred_weight_table(&br, sps, &slice_hdr);
    if(unlikely(result != SZ_H264_OK))
      return sz_err(h264_slice_result, result);
  }

  if(nal_ref_idc != 0)
  {
    h264_result result = dec_ref_pic_marking(&br, idr_pic_flag, sps, &slice_hdr);
    if(result != SZ_H264_OK)
      return sz_err(h264_slice_result, result);
  }

  if(pps->entropy_coding_mode_flag && slice_type != H264_SLICE_I && slice_type != H264_SLICE_SI)
  {
    if((slice_hdr.cabac_init_idc = ue_s()) > 2)
      return sz_err(h264_slice_result, SZ_H264_ERR_OUT_OF_RANGE);
  }

  slice_hdr.slice_qp_delta = se_s();
  const i64 slice_qp_y     = 26 + pps->pic_init_qp_minus26 + (i64)slice_hdr.slice_qp_delta;


  if(unlikely(slice_qp_y < -sps->qp_bd_offset_y || slice_qp_y > 51))
    return sz_err(h264_slice_result, SZ_H264_ERR_OUT_OF_RANGE);

  if(slice_type == H264_SLICE_SP || slice_type == H264_SLICE_SI)
  {
    if(slice_type == H264_SLICE_SP)
      slice_hdr.sp_for_switch_flag = u_s(1);

    slice_hdr.slice_qs_delta = se_s();
    const i64 qs_y           = 26 + pps->pic_init_qs_minus26 + slice_hdr.slice_qs_delta;

    if(unlikely(qs_y < 0 || qs_y > 51))
      return sz_err(h264_slice_result, SZ_H264_ERR_OUT_OF_RANGE);
  }

  if(pps->deblocking_filter_control_present_flag)
  {
    if(unlikely((slice_hdr.disable_deblocking_filter_idc = ue_s()) > 2))
      return sz_err(h264_slice_result, SZ_H264_ERR_OUT_OF_RANGE);

    if(slice_hdr.disable_deblocking_filter_idc != 1)
    {
      slice_hdr.slice_alpha_c0_offset_div2 = se_s();
      slice_hdr.slice_beta_offset_div2     = se_s();

      if(unlikely(slice_hdr.slice_alpha_c0_offset_div2 < -6 || slice_hdr.slice_alpha_c0_offset_div2 > 6
                  || slice_hdr.slice_beta_offset_div2 < -6 || slice_hdr.slice_beta_offset_div2 > 6))
        return sz_err(h264_slice_result, SZ_H264_ERR_OUT_OF_RANGE);
    }
  }

  /* slice_group_change_cycle omitted:
     * FMO is rejected during PPS parsing.
     * if( num_slice_groups_minus1 > 0 &&
     *  slice_group_map_type >= 3 && slice_group_map_type <= 5)
     *  is unreachable since I  have r.data.num_slice_groups_minus1 != 0 check in pps parsing
     */

  if(br.err)
    return sz_err(h264_slice_result, SZ_H264_ERR_OUT_OF_RANGE);

#undef ue_s
#undef se_s
#undef u_s

  return sz_ok(h264_slice_result, slice_hdr);
}

h264_result h264_get_frame(struct h264_decoder* decoder, const struct rtp_packet* _Nonnull packet, h264_frame_t* frame)
{
  // 96 = H264
  if(unlikely((packet->payload_type != RTP_PT_H264)))
    return SZ_H264_INVALID_SYNTAX;

  sz_span payload = packet->payload;

  const u8 nal = *sz_span_first(payload);

  // this is forbidden bit and must be 0
  if(unlikely(((nal >> 7) & 0x01) != 0))
    return SZ_H264_INVALID_SYNTAX;

  // reference important idicator
  const u8                nal_ref_idc   = (nal >> 5) & 0x03;
  const nal_packet_type_t nal_pkt_type  = get_nal_packet_type(nal);
  const u8                nal_unit_type = nal & 0x1F;

  // specs says:
  //  nal_ref_idc shall not be equal to 0 for NAL units with nal_unit_type equal to 5.
  //  nal_ref_idc shall be equal to 0 for all NAL units having nal_unit_type equal to 6, 9, 10, 11, or 12.
  switch(nal_unit_type)
  {
    case 5:
      if(nal_ref_idc == 0)
        return SZ_H264_INVALID_SYNTAX;
      break;

    case 6:
    case 9:
    case 10:
    case 11:
    case 12:
      if(nal_ref_idc != 0)
        return SZ_H264_INVALID_SYNTAX;
      break;

    default:
      break;
  }

  switch(nal_pkt_type)
  {
    case NAL_TYPE_SINGLE:

      if(nal_unit_type == H264_NAL_SPS)
      {
        h264_sps_result sps = h264_parse_sps(sz_span_subspan(payload, 1, payload.len - 1));
        if(sz_is_err(sps))
        {
          fprintf(stderr, "failed to parse sps error = %s\n", h264_result_str(sps.error));
          return sps.error;
        }
        decoder->sps[sps.data.seq_parameter_set_id] = sps.data;
        h264_sps_dump(&sps.data);

        printf("[SPS STORE] id=%u, max_num_ref_frames=%u\n", sps.data.seq_parameter_set_id,
            decoder->sps[sps.data.seq_parameter_set_id].max_num_ref_frames);
      }

      if(nal_unit_type == H264_NAL_PPS)
      {
        sz_span pps_payload = sz_span_subspan(payload, 1, payload.len - 1);
        if(unlikely(sz_span_is_null(pps_payload)))
          return SZ_H264_MEMORY_ERROR;

        h264_pps_result pps = h264_parse_pps(pps_payload, decoder->sps);

        if(unlikely(sz_is_err(pps)))
        {
          fprintf(stderr, "failed to parse pps error = %s\n", h264_result_str(pps.error));
          return pps.error;
        }

        h264_pps_dump(&pps.data);
        decoder->pps[pps.data.pic_parameter_set_id] = pps.data;
      }

      if(nal_unit_type == H264_NAL_SLICE || nal_unit_type == H264_NAL_IDR)
      {
        h264_slice_result slice = h264_parse_slice(
            sz_span_subspan(payload, 1, payload.len - 1), decoder->sps, decoder->pps, nal_unit_type, nal_ref_idc);

        if(unlikely(sz_is_err(slice)))
        {
          fprintf(stderr, "failed to parse IDR slice error: %s\n", h264_result_str(slice.error));
          return slice.error;
        }

        h264_slice_header_dump(&slice.data);

        const struct h264_picture_parameter_set* const  pps = &decoder->pps[slice.data.pic_parameter_set_id];
        const struct h264_sequence_parameter_set* const sps = &decoder->sps[pps->seq_parameter_set_id];

        /* Annex A.2 — Profile constraints */
        const h264_result result = h264_validate_profile(sps, pps, &slice.data, nal_unit_type);

        if(unlikely(result != SZ_H264_OK))
        {
          /* temp */
          fprintf(stderr, "h264_validate_profile() failed %s\n", h264_result_str(result));
          return result;
        }
      }

      handle_nal_single(payload, frame);
      break;

    // Aggregation Packets
    case NAL_TYPE_STAP_A:
      printf("nal stap-a not implemented\n");
      return SZ_H264_NOT_IMPLEMENTED;

    case NAL_TYPE_FU_A:
      printf("nal fu-a not implemented\n");
      return SZ_H264_NOT_IMPLEMENTED;

    case NAL_TYPE_UNKNOWN:
    case NAL_UNDEFINED:
      return SZ_H264_INTERNAL_ERROR;
  }
  return SZ_H264_OK;
}
