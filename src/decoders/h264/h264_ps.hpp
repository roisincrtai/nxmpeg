#pragma once

#include "decoders/h264/h264_bitstream.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace nx::h264 {

struct Sps {
    bool valid = false;
    int profile_idc = 0;
    int constraint_flags = 0;
    int level_idc = 0;
    int id = 0;
    int chroma_format_idc = 1;
    bool separate_colour_plane = false;
    int bit_depth_luma = 8;
    int bit_depth_chroma = 8;
    bool transform_bypass = false;
    bool scaling_present = false;
    std::uint8_t scaling4[6][16]{};
    std::uint8_t scaling8[6][64]{};
    int log2_max_frame_num = 4;
    int poc_type = 0;
    int log2_max_poc_lsb = 4;
    bool delta_pic_order_always_zero = false;
    int offset_for_non_ref_pic = 0;
    int offset_for_top_to_bottom_field = 0;
    int num_ref_frames_in_poc_cycle = 0;
    std::vector<int> offset_for_ref_frame;
    int max_num_ref_frames = 0;
    bool gaps_allowed = false;
    int mb_width = 0;
    int mb_height = 0;
    bool frame_mbs_only = true;
    bool mbaff = false;
    bool direct_8x8_inference = false;
    int crop_left = 0;
    int crop_right = 0;
    int crop_top = 0;
    int crop_bottom = 0;
    int sar_num = 0;
    int sar_den = 1;
    bool bitstream_restriction = false;
    int num_reorder_frames = -1;
    int max_dec_frame_buffering = -1;
};

struct Pps {
    bool valid = false;
    int id = 0;
    int sps_id = 0;
    bool cabac = false;
    bool bottom_field_pic_order_present = false;
    int num_slice_groups = 1;
    int num_ref_idx_default[2] = {1, 1};
    bool weighted_pred = false;
    int weighted_bipred_idc = 0;
    int pic_init_qp = 26;
    int pic_init_qs = 26;
    int chroma_qp_offset[2] = {0, 0};
    bool deblocking_control_present = false;
    bool constrained_intra_pred = false;
    bool redundant_pic_cnt_present = false;
    bool transform_8x8_mode = false;
    bool scaling_present = false;
    int scaling_mode[12]{};
    std::uint8_t scaling4[6][16]{};
    std::uint8_t scaling8[6][64]{};
};

int parse_sps(BitReader &br, Sps &sps);
int parse_pps(BitReader &br, const std::array<Sps, 32> &sps_list, Pps &pps);
int max_dpb_frames(const Sps &sps);
void resolve_scaling(const Sps &sps, const Pps &pps, std::uint8_t out4[6][16], std::uint8_t out8[6][64]);

}
