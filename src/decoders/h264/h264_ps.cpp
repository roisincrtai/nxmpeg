#include "decoders/h264/h264_ps.hpp"

#include "libnxutil/error.hpp"

#include <algorithm>
#include <cstring>

namespace nx::h264 {

namespace {

int read_scaling_list(BitReader &br, std::uint8_t *out, int size) {
    const std::uint8_t *scan = size == 16 ? zigzag_4x4 : zigzag_8x8;
    int last = 8;
    int next = 8;
    for (int j = 0; j < size; ++j) {
        if (next != 0) {
            const int delta = br.se();
            if (delta < -128 || delta > 127) {
                return -1;
            }
            next = (last + delta + 256) % 256;
            if (j == 0 && next == 0) {
                return 2;
            }
        }
        const int value = next == 0 ? last : next;
        out[scan[j]] = static_cast<std::uint8_t>(value);
        last = value;
    }
    return 1;
}

void skip_hrd(BitReader &br) {
    const std::uint32_t count = br.ue() + 1;
    br.skip(8);
    for (std::uint32_t i = 0; i < count && i < 32; ++i) {
        br.ue();
        br.ue();
        br.skip(1);
    }
    br.skip(20);
}

void parse_vui(BitReader &br, Sps &sps) {
    static const int sar_table[17][2] = {{0, 1},   {1, 1},   {12, 11}, {10, 11}, {16, 11}, {40, 33},
                                         {24, 11}, {20, 11}, {32, 11}, {80, 33}, {18, 11}, {15, 11},
                                         {64, 33}, {160, 99}, {4, 3},  {3, 2},   {2, 1}};
    if (br.flag()) {
        const int idc = static_cast<int>(br.read(8));
        if (idc == 255) {
            sps.sar_num = static_cast<int>(br.read(16));
            sps.sar_den = static_cast<int>(br.read(16));
        } else if (idc < 17) {
            sps.sar_num = sar_table[idc][0];
            sps.sar_den = sar_table[idc][1];
        }
    }
    if (br.flag()) {
        br.skip(1);
    }
    if (br.flag()) {
        br.skip(4);
        if (br.flag()) {
            br.skip(24);
        }
    }
    if (br.flag()) {
        br.ue();
        br.ue();
    }
    if (br.flag()) {
        br.skip(32);
        br.skip(32);
        br.skip(1);
    }
    const bool nal_hrd = br.flag();
    if (nal_hrd) {
        skip_hrd(br);
    }
    const bool vcl_hrd = br.flag();
    if (vcl_hrd) {
        skip_hrd(br);
    }
    if (nal_hrd || vcl_hrd) {
        br.skip(1);
    }
    br.skip(1);
    if (br.overrun()) {
        return;
    }
    sps.bitstream_restriction = br.flag();
    if (sps.bitstream_restriction) {
        br.skip(1);
        br.ue();
        br.ue();
        br.ue();
        br.ue();
        const std::uint32_t reorder = br.ue();
        const std::uint32_t buffering = br.ue();
        if (br.overrun() || reorder > 16 || buffering > 16) {
            sps.bitstream_restriction = false;
            return;
        }
        sps.num_reorder_frames = static_cast<int>(reorder);
        sps.max_dec_frame_buffering = static_cast<int>(buffering);
    }
}

}

int parse_sps(BitReader &br, Sps &sps) {
    sps = Sps{};
    sps.profile_idc = static_cast<int>(br.read(8));
    sps.constraint_flags = static_cast<int>(br.read(8));
    sps.level_idc = static_cast<int>(br.read(8));
    const std::uint32_t id = br.ue();
    if (id > 31) {
        return ERROR_INVALIDDATA;
    }
    sps.id = static_cast<int>(id);
    int modes[12]{};
    const int p = sps.profile_idc;
    if (p == 100 || p == 110 || p == 122 || p == 244 || p == 44 || p == 83 || p == 86 || p == 118 || p == 128 ||
        p == 138 || p == 139 || p == 134 || p == 135) {
        const std::uint32_t cf = br.ue();
        if (cf > 3) {
            return ERROR_INVALIDDATA;
        }
        sps.chroma_format_idc = static_cast<int>(cf);
        if (cf == 3) {
            sps.separate_colour_plane = br.flag();
        }
        const std::uint32_t bdl = br.ue();
        const std::uint32_t bdc = br.ue();
        if (bdl > 6 || bdc > 6) {
            return ERROR_INVALIDDATA;
        }
        sps.bit_depth_luma = static_cast<int>(bdl) + 8;
        sps.bit_depth_chroma = static_cast<int>(bdc) + 8;
        sps.transform_bypass = br.flag();
        sps.scaling_present = br.flag();
        if (sps.scaling_present) {
            const int count = cf != 3 ? 8 : 12;
            for (int i = 0; i < count; ++i) {
                if (br.flag()) {
                    const int r = i < 6 ? read_scaling_list(br, sps.scaling4[i], 16)
                                        : read_scaling_list(br, sps.scaling8[i - 6], 64);
                    if (r < 0) {
                        return ERROR_INVALIDDATA;
                    }
                    modes[i] = r;
                }
            }
        }
    }
    for (int i = 0; i < 6; ++i) {
        if (!sps.scaling_present) {
            std::memset(sps.scaling4[i], 16, 16);
        } else if (modes[i] == 2 || (modes[i] == 0 && (i == 0 || i == 3))) {
            std::memcpy(sps.scaling4[i], default_scaling_4x4[i < 3 ? 0 : 1], 16);
        } else if (modes[i] == 0) {
            std::memcpy(sps.scaling4[i], sps.scaling4[i - 1], 16);
        }
    }
    for (int k = 0; k < 6; ++k) {
        if (!sps.scaling_present) {
            std::memset(sps.scaling8[k], 16, 64);
        } else if (modes[k + 6] == 2 || (modes[k + 6] == 0 && k < 2)) {
            std::memcpy(sps.scaling8[k], default_scaling_8x8[k & 1], 64);
        } else if (modes[k + 6] == 0) {
            std::memcpy(sps.scaling8[k], sps.scaling8[k - 2], 64);
        }
    }
    const std::uint32_t lmfn = br.ue();
    if (lmfn > 12) {
        return ERROR_INVALIDDATA;
    }
    sps.log2_max_frame_num = static_cast<int>(lmfn) + 4;
    const std::uint32_t poc_type = br.ue();
    if (poc_type > 2) {
        return ERROR_INVALIDDATA;
    }
    sps.poc_type = static_cast<int>(poc_type);
    if (poc_type == 0) {
        const std::uint32_t l = br.ue();
        if (l > 12) {
            return ERROR_INVALIDDATA;
        }
        sps.log2_max_poc_lsb = static_cast<int>(l) + 4;
    } else if (poc_type == 1) {
        sps.delta_pic_order_always_zero = br.flag();
        sps.offset_for_non_ref_pic = br.se();
        sps.offset_for_top_to_bottom_field = br.se();
        const std::uint32_t n = br.ue();
        if (n > 255) {
            return ERROR_INVALIDDATA;
        }
        sps.num_ref_frames_in_poc_cycle = static_cast<int>(n);
        sps.offset_for_ref_frame.resize(n);
        for (std::uint32_t i = 0; i < n; ++i) {
            sps.offset_for_ref_frame[i] = br.se();
        }
    }
    const std::uint32_t refs = br.ue();
    if (refs > 16) {
        return ERROR_INVALIDDATA;
    }
    sps.max_num_ref_frames = static_cast<int>(refs);
    sps.gaps_allowed = br.flag();
    const std::uint32_t w = br.ue() + 1;
    const std::uint32_t h = br.ue() + 1;
    sps.frame_mbs_only = br.flag();
    if (!sps.frame_mbs_only) {
        sps.mbaff = br.flag();
    }
    const std::uint32_t frame_h = sps.frame_mbs_only ? h : h * 2;
    if (w > 1024 || frame_h > 1024 || w * frame_h > 139264) {
        return ERROR_INVALIDDATA;
    }
    sps.mb_width = static_cast<int>(w);
    sps.mb_height = static_cast<int>(frame_h);
    sps.direct_8x8_inference = br.flag();
    if (br.flag()) {
        const std::uint32_t cl = br.ue();
        const std::uint32_t cr = br.ue();
        const std::uint32_t ct = br.ue();
        const std::uint32_t cb = br.ue();
        const int unit_x = sps.chroma_format_idc == 1 || sps.chroma_format_idc == 2 ? 2 : 1;
        const int unit_y = (sps.chroma_format_idc == 1 ? 2 : 1) * (sps.frame_mbs_only ? 1 : 2);
        const std::uint64_t width = static_cast<std::uint64_t>(sps.mb_width) * 16;
        const std::uint64_t height = static_cast<std::uint64_t>(sps.mb_height) * 16;
        if ((static_cast<std::uint64_t>(cl) + cr) * unit_x < width &&
            (static_cast<std::uint64_t>(ct) + cb) * unit_y < height) {
            sps.crop_left = static_cast<int>(cl) * unit_x;
            sps.crop_right = static_cast<int>(cr) * unit_x;
            sps.crop_top = static_cast<int>(ct) * unit_y;
            sps.crop_bottom = static_cast<int>(cb) * unit_y;
        }
    }
    if (br.flag()) {
        parse_vui(br, sps);
    }
    if (br.overrun() && !sps.bitstream_restriction) {
        if (sps.mb_width == 0) {
            return ERROR_INVALIDDATA;
        }
    }
    sps.valid = true;
    return 0;
}

int parse_pps(BitReader &br, const std::array<Sps, 32> &sps_list, Pps &pps) {
    pps = Pps{};
    const std::uint32_t id = br.ue();
    const std::uint32_t sps_id = br.ue();
    if (id > 255 || sps_id > 31) {
        return ERROR_INVALIDDATA;
    }
    pps.id = static_cast<int>(id);
    pps.sps_id = static_cast<int>(sps_id);
    pps.cabac = br.flag();
    pps.bottom_field_pic_order_present = br.flag();
    const std::uint32_t groups = br.ue() + 1;
    if (groups > 8) {
        return ERROR_INVALIDDATA;
    }
    pps.num_slice_groups = static_cast<int>(groups);
    if (groups > 1) {
        return ERROR_PATCHWELCOME;
    }
    const std::uint32_t r0 = br.ue() + 1;
    const std::uint32_t r1 = br.ue() + 1;
    if (r0 > 32 || r1 > 32) {
        return ERROR_INVALIDDATA;
    }
    pps.num_ref_idx_default[0] = static_cast<int>(r0);
    pps.num_ref_idx_default[1] = static_cast<int>(r1);
    pps.weighted_pred = br.flag();
    pps.weighted_bipred_idc = static_cast<int>(br.read(2));
    pps.pic_init_qp = 26 + br.se();
    pps.pic_init_qs = 26 + br.se();
    pps.chroma_qp_offset[0] = br.se();
    if (pps.chroma_qp_offset[0] < -12 || pps.chroma_qp_offset[0] > 12 || pps.pic_init_qp < -26 || pps.pic_init_qp > 51) {
        return ERROR_INVALIDDATA;
    }
    pps.chroma_qp_offset[1] = pps.chroma_qp_offset[0];
    pps.deblocking_control_present = br.flag();
    pps.constrained_intra_pred = br.flag();
    pps.redundant_pic_cnt_present = br.flag();
    if (br.more_rbsp_data()) {
        pps.transform_8x8_mode = br.flag();
        pps.scaling_present = br.flag();
        if (pps.scaling_present) {
            const int chroma_format = sps_list[pps.sps_id].valid ? sps_list[pps.sps_id].chroma_format_idc : 1;
            const int count = 6 + (chroma_format != 3 ? 2 : 6) * (pps.transform_8x8_mode ? 1 : 0);
            for (int i = 0; i < count; ++i) {
                if (br.flag()) {
                    const int r = i < 6 ? read_scaling_list(br, pps.scaling4[i], 16)
                                        : read_scaling_list(br, pps.scaling8[i - 6], 64);
                    if (r < 0) {
                        return ERROR_INVALIDDATA;
                    }
                    pps.scaling_mode[i] = r;
                }
            }
        }
        pps.chroma_qp_offset[1] = br.se();
        if (pps.chroma_qp_offset[1] < -12 || pps.chroma_qp_offset[1] > 12) {
            return ERROR_INVALIDDATA;
        }
    }
    if (br.overrun()) {
        return ERROR_INVALIDDATA;
    }
    pps.valid = true;
    return 0;
}

void resolve_scaling(const Sps &sps, const Pps &pps, std::uint8_t out4[6][16], std::uint8_t out8[6][64]) {
    if (!pps.scaling_present) {
        std::memcpy(out4, sps.scaling4, sizeof(sps.scaling4));
        std::memcpy(out8, sps.scaling8, sizeof(sps.scaling8));
        return;
    }
    for (int i = 0; i < 6; ++i) {
        const int mode = pps.scaling_mode[i];
        if (mode == 1) {
            std::memcpy(out4[i], pps.scaling4[i], 16);
        } else if (mode == 2) {
            std::memcpy(out4[i], default_scaling_4x4[i < 3 ? 0 : 1], 16);
        } else if (i == 0 || i == 3) {
            std::memcpy(out4[i], sps.scaling_present ? sps.scaling4[i] : default_scaling_4x4[i < 3 ? 0 : 1], 16);
        } else {
            std::memcpy(out4[i], out4[i - 1], 16);
        }
    }
    for (int k = 0; k < 6; ++k) {
        const int mode = pps.scaling_mode[k + 6];
        if (mode == 1) {
            std::memcpy(out8[k], pps.scaling8[k], 64);
        } else if (mode == 2) {
            std::memcpy(out8[k], default_scaling_8x8[k & 1], 64);
        } else if (k < 2) {
            std::memcpy(out8[k], sps.scaling_present ? sps.scaling8[k] : default_scaling_8x8[k & 1], 64);
        } else {
            std::memcpy(out8[k], out8[k - 2], 64);
        }
    }
}

int max_dpb_frames(const Sps &sps) {
    static const int table[][2] = {{9, 396},     {10, 396},    {11, 900},    {12, 2376},   {13, 2376},  {20, 2376},
                                   {21, 4752},   {22, 8100},   {30, 8100},   {31, 18000},  {32, 20480}, {40, 32768},
                                   {41, 32768},  {42, 34816},  {50, 110400}, {51, 184320}, {52, 184320}};
    int mbs = 184320;
    for (const auto &e : table) {
        if (e[0] == sps.level_idc) {
            mbs = e[1];
        }
    }
    const int frame_mbs = std::max(1, sps.mb_width * sps.mb_height);
    return std::clamp(mbs / frame_mbs, 1, 16);
}

}
