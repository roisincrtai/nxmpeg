#include "decoders/h264/h264_dec.hpp"

#include "libnxutil/error.hpp"

#include <algorithm>
#include <cstring>

namespace nx::h264 {

namespace {

bool same_picture(const SliceHeader &a, const SliceHeader &b, const Sps &sps) {
    if (a.frame_num != b.frame_num || a.pps_id != b.pps_id || a.field_pic != b.field_pic ||
        a.bottom_field != b.bottom_field) {
        return false;
    }
    if ((a.nal_ref_idc == 0) != (b.nal_ref_idc == 0)) {
        return false;
    }
    if (a.idr != b.idr || (a.idr && a.idr_pic_id != b.idr_pic_id)) {
        return false;
    }
    if (sps.poc_type == 0 && (a.poc_lsb != b.poc_lsb || a.delta_poc_bottom != b.delta_poc_bottom)) {
        return false;
    }
    if (sps.poc_type == 1 && (a.delta_poc[0] != b.delta_poc[0] || a.delta_poc[1] != b.delta_poc[1])) {
        return false;
    }
    return true;
}

}

Decoder::Decoder() {
    for (int blk = 0; blk < 16; ++blk) {
        z_table_[block_y(blk)][block_x(blk)] = static_cast<std::uint8_t>(blk);
    }
}

void Decoder::reset() {
    dpb_.clear();
    output_.clear();
    cur_.reset();
    pic_open_ = false;
    pic_mbs_decoded_ = 0;
    last_output_poc_ = INT32_MIN;
    output_gate_ = false;
    have_idr_ = false;
    prev_poc_msb_ = 0;
    prev_poc_lsb_ = 0;
    prev_frame_num_offset_ = 0;
    prev_frame_num_ = 0;
    prev_ref_frame_num_ = 0;
    prev_pic_mmco5_ = false;
    prev_ref_mmco5_ = false;
    max_long_term_idx_ = -1;
}

int Decoder::decode_extradata(const std::vector<std::uint8_t> &extra) {
    if (extra.empty()) {
        nal_length_size_ = 0;
        return 0;
    }
    if (extra[0] == 1) {
        if (extra.size() < 7) {
            return ERROR_INVALIDDATA;
        }
        nal_length_size_ = (extra[4] & 3) + 1;
        std::size_t at = 5;
        for (int pass = 0; pass < 2; ++pass) {
            if (at >= extra.size()) {
                return pass == 0 ? ERROR_INVALIDDATA : 0;
            }
            int count = pass == 0 ? (extra[at] & 0x1f) : extra[at];
            ++at;
            for (int i = 0; i < count; ++i) {
                if (at + 2 > extra.size()) {
                    return ERROR_INVALIDDATA;
                }
                const std::size_t len = (static_cast<std::size_t>(extra[at]) << 8) | extra[at + 1];
                at += 2;
                if (at + len > extra.size()) {
                    return ERROR_INVALIDDATA;
                }
                decode_nal(extra.data() + at, len, NO_PTS);
                at += len;
            }
        }
        for (const Sps &sps : sps_list_) {
            if (sps.valid && !sps_set_) {
                out_width_ = sps.mb_width * 16 - sps.crop_left - sps.crop_right;
                out_height_ = sps.mb_height * 16 - sps.crop_top - sps.crop_bottom;
                break;
            }
        }
        return 0;
    }
    nal_length_size_ = 0;
    return decode_packet(extra.data(), extra.size(), NO_PTS);
}

int Decoder::decode_packet(const std::uint8_t *data, std::size_t size, std::int64_t pts) {
    int result = 0;
    bool length_mode = nal_length_size_ > 0;
    if (length_mode && size >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1) {
        length_mode = false;
    }
    if (length_mode) {
        std::size_t at = 0;
        bool valid = true;
        while (at + static_cast<std::size_t>(nal_length_size_) <= size) {
            std::size_t len = 0;
            for (int i = 0; i < nal_length_size_; ++i) {
                len = (len << 8) | data[at + i];
            }
            at += static_cast<std::size_t>(nal_length_size_);
            if (len > size - at) {
                valid = at == static_cast<std::size_t>(nal_length_size_) ? false : valid;
                break;
            }
            const int r = decode_nal(data + at, len, pts);
            if (r == ERROR_PATCHWELCOME) {
                result = r;
            }
            at += len;
        }
        if (!valid) {
            length_mode = false;
        } else {
            if (pic_open_ && pic_mbs_decoded_ >= mb_count_) {
                finish_picture();
            }
            return result;
        }
    }
    std::size_t i = 0;
    std::size_t nal_start = SIZE_MAX;
    while (i + 2 < size) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            if (nal_start != SIZE_MAX) {
                std::size_t end = i;
                while (end > nal_start && data[end - 1] == 0) {
                    --end;
                }
                const int r = decode_nal(data + nal_start, end - nal_start, pts);
                if (r == ERROR_PATCHWELCOME) {
                    result = r;
                }
            }
            i += 3;
            nal_start = i;
            continue;
        }
        ++i;
    }
    if (nal_start != SIZE_MAX && nal_start < size) {
        std::size_t end = size;
        while (end > nal_start && data[end - 1] == 0) {
            --end;
        }
        const int r = decode_nal(data + nal_start, end - nal_start, pts);
        if (r == ERROR_PATCHWELCOME) {
            result = r;
        }
    }
    if (pic_open_ && pic_mbs_decoded_ >= mb_count_) {
        finish_picture();
    }
    return result;
}

int Decoder::decode_nal(const std::uint8_t *data, std::size_t size, std::int64_t pts) {
    if (size < 1 || (data[0] & 0x80)) {
        return 0;
    }
    const int nal_ref_idc = (data[0] >> 5) & 3;
    const int type = data[0] & 0x1f;
    switch (type) {
    case 1:
    case 5: {
        nal_to_rbsp(data + 1, size - 1, rbsp_);
        BitReader br(rbsp_.data(), rbsp_.size());
        return decode_slice(br, type, nal_ref_idc, pts);
    }
    case 7: {
        if (pic_open_) {
            finish_picture();
        }
        nal_to_rbsp(data + 1, size - 1, rbsp_);
        BitReader br(rbsp_.data(), rbsp_.size());
        Sps sps;
        if (parse_sps(br, sps) == 0) {
            sps_list_[static_cast<std::size_t>(sps.id)] = sps;
            ++sps_gen_[static_cast<std::size_t>(sps.id)];
        }
        return 0;
    }
    case 8: {
        if (pic_open_) {
            finish_picture();
        }
        nal_to_rbsp(data + 1, size - 1, rbsp_);
        BitReader br(rbsp_.data(), rbsp_.size());
        Pps pps;
        const int r = parse_pps(br, sps_list_, pps);
        if (r == 0) {
            pps_list_[static_cast<std::size_t>(pps.id)] = pps;
            ++pps_gen_[static_cast<std::size_t>(pps.id)];
        }
        return r == ERROR_PATCHWELCOME ? r : 0;
    }
    case 6:
    case 9:
    case 10:
    case 11:
        if (pic_open_) {
            finish_picture();
        }
        return 0;
    default:
        return 0;
    }
}

int Decoder::activate_sps(const Sps &sps) {
    if (sps.chroma_format_idc != 1 || sps.bit_depth_luma != 8 || sps.bit_depth_chroma != 8 || sps.mbaff ||
        sps.separate_colour_plane || sps.transform_bypass) {
        return ERROR_PATCHWELCOME;
    }
    const bool resize = !sps_set_ || sps.mb_width != mb_width_ || sps.mb_height != mb_height_;
    if (resize) {
        if (pic_open_) {
            finish_picture();
        }
        bump(true);
        dpb_.clear();
        mb_width_ = sps.mb_width;
        mb_height_ = sps.mb_height;
        mb_count_ = mb_width_ * mb_height_;
        w4_ = mb_width_ * 4;
        const std::size_t n4 = static_cast<std::size_t>(mb_count_) * 16;
        mb_info_.assign(static_cast<std::size_t>(mb_count_), MbInfo{});
        nnz_.assign(n4, 0);
        nz_deblock_.assign(n4, 0);
        ipred_.assign(n4, 2);
        for (int p = 0; p < 2; ++p) {
            nnz_c_[p].assign(static_cast<std::size_t>(mb_count_) * 4, 0);
            mvd_abs_[p][0].assign(n4, 0);
            mvd_abs_[p][1].assign(n4, 0);
        }
    }
    out_width_ = sps.mb_width * 16 - sps.crop_left - sps.crop_right;
    out_height_ = sps.mb_height * 16 - sps.crop_top - sps.crop_bottom;
    max_frame_num_ = 1 << sps.log2_max_frame_num;
    if (sps.poc_type == 2) {
        reorder_depth_ = 0;
    } else if (sps.bitstream_restriction) {
        reorder_depth_ = sps.num_reorder_frames;
    } else {
        reorder_depth_ = max_dpb_frames(sps);
    }
    sps_active_ = sps;
    active_sps_gen_ = sps_gen_[static_cast<std::size_t>(sps.id)];
    sps_set_ = true;
    dequant_valid_ = false;
    return 0;
}

int Decoder::parse_slice_header(BitReader &br, SliceHeader &sh, int nal_type, int nal_ref_idc) {
    sh = SliceHeader{};
    sh.nal_unit_type = nal_type;
    sh.nal_ref_idc = nal_ref_idc;
    sh.idr = nal_type == 5;
    sh.first_mb = static_cast<int>(br.ue());
    std::uint32_t st = br.ue();
    if (st > 9) {
        return ERROR_INVALIDDATA;
    }
    sh.slice_type = static_cast<int>(st % 5);
    const std::uint32_t pps_id = br.ue();
    if (pps_id > 255 || !pps_list_[pps_id].valid) {
        return ERROR_INVALIDDATA;
    }
    sh.pps_id = static_cast<int>(pps_id);
    const Pps &pps = pps_list_[pps_id];
    const Sps &sps = sps_list_[static_cast<std::size_t>(pps.sps_id)];
    if (!sps.valid) {
        return ERROR_INVALIDDATA;
    }
    if (sh.slice_type == SLICE_SP || sh.slice_type == SLICE_SI) {
        return ERROR_PATCHWELCOME;
    }
    if (sps.separate_colour_plane) {
        br.skip(2);
    }
    sh.frame_num = static_cast<int>(br.read(sps.log2_max_frame_num));
    if (!sps.frame_mbs_only) {
        sh.field_pic = br.flag();
        if (sh.field_pic) {
            sh.bottom_field = br.flag();
        }
    }
    if (sh.idr) {
        sh.idr_pic_id = static_cast<int>(br.ue());
    }
    if (sps.poc_type == 0) {
        sh.poc_lsb = static_cast<int>(br.read(sps.log2_max_poc_lsb));
        if (pps.bottom_field_pic_order_present && !sh.field_pic) {
            sh.delta_poc_bottom = br.se();
        }
    } else if (sps.poc_type == 1 && !sps.delta_pic_order_always_zero) {
        sh.delta_poc[0] = br.se();
        if (pps.bottom_field_pic_order_present && !sh.field_pic) {
            sh.delta_poc[1] = br.se();
        }
    }
    if (pps.redundant_pic_cnt_present) {
        sh.redundant_pic_cnt = static_cast<int>(br.ue());
    }
    if (sh.slice_type == SLICE_B) {
        sh.direct_spatial = br.flag();
    }
    if (sh.slice_type == SLICE_P || sh.slice_type == SLICE_B) {
        sh.num_ref_idx[0] = pps.num_ref_idx_default[0];
        sh.num_ref_idx[1] = sh.slice_type == SLICE_B ? pps.num_ref_idx_default[1] : 0;
        if (br.flag()) {
            sh.num_ref_idx[0] = static_cast<int>(br.ue()) + 1;
            if (sh.slice_type == SLICE_B) {
                sh.num_ref_idx[1] = static_cast<int>(br.ue()) + 1;
            }
        }
        const int limit = sh.field_pic ? 32 : 16;
        if (sh.num_ref_idx[0] > limit || sh.num_ref_idx[1] > limit || sh.num_ref_idx[0] < 1) {
            return ERROR_INVALIDDATA;
        }
        const int lists = sh.slice_type == SLICE_B ? 2 : 1;
        for (int l = 0; l < lists; ++l) {
            sh.list_mod[l] = br.flag();
            if (sh.list_mod[l]) {
                for (int n = 0;; ++n) {
                    const std::uint32_t idc = br.ue();
                    if (idc == 3) {
                        break;
                    }
                    if (idc > 5 || n > 32 || br.overrun()) {
                        return ERROR_INVALIDDATA;
                    }
                    if (idc > 2) {
                        return ERROR_PATCHWELCOME;
                    }
                    const std::uint32_t v = br.ue();
                    sh.mods[l].emplace_back(static_cast<int>(idc), static_cast<int>(v));
                }
            }
        }
    }
    if ((pps.weighted_pred && sh.slice_type == SLICE_P) || (pps.weighted_bipred_idc == 1 && sh.slice_type == SLICE_B)) {
        const std::uint32_t ld = br.ue();
        const std::uint32_t cd = br.ue();
        if (ld > 7 || cd > 7) {
            return ERROR_INVALIDDATA;
        }
        sh.luma_log2_denom = static_cast<int>(ld);
        sh.chroma_log2_denom = static_cast<int>(cd);
        const int lists = sh.slice_type == SLICE_B ? 2 : 1;
        for (int l = 0; l < lists; ++l) {
            for (int i = 0; i < sh.num_ref_idx[l]; ++i) {
                sh.luma_weight[l][i] = 1 << sh.luma_log2_denom;
                sh.luma_offset[l][i] = 0;
                if (br.flag()) {
                    sh.luma_weight[l][i] = br.se();
                    sh.luma_offset[l][i] = br.se();
                }
                for (int c = 0; c < 2; ++c) {
                    sh.chroma_weight[l][i][c] = 1 << sh.chroma_log2_denom;
                    sh.chroma_offset[l][i][c] = 0;
                }
                if (br.flag()) {
                    for (int c = 0; c < 2; ++c) {
                        sh.chroma_weight[l][i][c] = br.se();
                        sh.chroma_offset[l][i][c] = br.se();
                    }
                }
            }
        }
    }
    if (nal_ref_idc != 0) {
        if (sh.idr) {
            sh.no_output_of_prior_pics = br.flag();
            sh.long_term_reference = br.flag();
        } else {
            sh.adaptive_marking = br.flag();
            if (sh.adaptive_marking) {
                for (int n = 0;; ++n) {
                    Mmco m;
                    m.op = static_cast<int>(br.ue());
                    if (m.op == 0) {
                        break;
                    }
                    if (m.op > 6 || n > 66 || br.overrun()) {
                        return ERROR_INVALIDDATA;
                    }
                    if (m.op == 1 || m.op == 3) {
                        m.diff = static_cast<int>(br.ue());
                    }
                    if (m.op == 2) {
                        m.long_term_pic_num = static_cast<int>(br.ue());
                    }
                    if (m.op == 3 || m.op == 6) {
                        m.long_term_idx = static_cast<int>(br.ue());
                    }
                    if (m.op == 4) {
                        m.max_long_term_idx_plus1 = static_cast<int>(br.ue());
                    }
                    sh.mmcos.push_back(m);
                }
            }
        }
    }
    if (pps.cabac && sh.slice_type != SLICE_I) {
        const std::uint32_t idc = br.ue();
        if (idc > 2) {
            return ERROR_INVALIDDATA;
        }
        sh.cabac_init_idc = static_cast<int>(idc);
    }
    sh.qp = pps.pic_init_qp + br.se();
    if (sh.qp < 0 || sh.qp > 51) {
        return ERROR_INVALIDDATA;
    }
    if (pps.deblocking_control_present) {
        const std::uint32_t d = br.ue();
        if (d > 2) {
            return ERROR_INVALIDDATA;
        }
        sh.disable_deblock = static_cast<int>(d);
        if (d != 1) {
            const int a = br.se();
            const int b = br.se();
            if (a < -6 || a > 6 || b < -6 || b > 6) {
                return ERROR_INVALIDDATA;
            }
            sh.alpha_offset = a * 2;
            sh.beta_offset = b * 2;
        }
    }
    if (br.overrun()) {
        return ERROR_INVALIDDATA;
    }
    return 0;
}

int Decoder::decode_slice(BitReader &br, int nal_type, int nal_ref_idc, std::int64_t pts) {
    SliceHeader sh;
    int r = parse_slice_header(br, sh, nal_type, nal_ref_idc);
    if (r < 0) {
        return r;
    }
    if (sh.redundant_pic_cnt > 0) {
        return 0;
    }
    const Pps &pps = pps_list_[static_cast<std::size_t>(sh.pps_id)];
    const Sps &sps = sps_list_[static_cast<std::size_t>(pps.sps_id)];
    if (sh.field_pic) {
        return ERROR_PATCHWELCOME;
    }
    if (pic_open_) {
        const bool new_pic = sh.first_mb == 0 || !same_picture(first_sh_, sh, sps_active_) ||
                             mb_info_[static_cast<std::size_t>(std::min(sh.first_mb, mb_count_ - 1))].slice >= 0;
        if (new_pic) {
            finish_picture();
        }
    }
    if (!pic_open_) {
        const bool changed = !sps_set_ || pps.sps_id != sps_active_.id ||
                             sps_gen_[static_cast<std::size_t>(pps.sps_id)] != active_sps_gen_;
        if (changed) {
            r = activate_sps(sps);
            if (r < 0) {
                return r;
            }
        }
        if (!have_idr_ && !sh.idr && sh.slice_type != SLICE_I) {
            return 0;
        }
        r = start_picture(sh, pts);
        if (r < 0) {
            return r;
        }
    } else if (pps.sps_id != sps_active_.id) {
        return ERROR_INVALIDDATA;
    }
    if (sh.first_mb >= mb_count_) {
        return ERROR_INVALIDDATA;
    }
    const bool pps_changed = !pps_.valid || pps_.id != pps.id || pps_gen_[static_cast<std::size_t>(pps.id)] != active_pps_gen_;
    active_pps_gen_ = pps_gen_[static_cast<std::size_t>(pps.id)];
    pps_ = pps;
    if (pps_changed || !dequant_valid_) {
        update_dequant();
    }
    sh_ = sh;
    slice_num_ = static_cast<int>(slice_deblock_.size());
    slice_deblock_.push_back(SliceDeblock{sh.disable_deblock, sh.alpha_offset, sh.beta_offset});
    r = build_ref_lists(sh);
    if (r < 0) {
        return r;
    }
    setup_slice_tables(sh);
    return decode_slice_data(br);
}

void Decoder::update_dequant() {
    resolve_scaling(sps_active_, pps_, scaling4_, scaling8_);
    for (int list = 0; list < 6; ++list) {
        for (int qp = 0; qp < 52; ++qp) {
            const int m = qp % 6;
            const int shift = qp / 6;
            for (int pos = 0; pos < 16; ++pos) {
                const int i = pos >> 2;
                const int j = pos & 3;
                const int v = norm_adjust_4x4[m][(i & 1) + (j & 1)];
                dq4_[list][qp][pos] = (scaling4_[list][pos] * v) << shift;
            }
            for (int pos = 0; pos < 64; ++pos) {
                const int i = pos >> 3;
                const int j = pos & 7;
                int idx;
                if (i % 4 == 0 && j % 4 == 0) {
                    idx = 0;
                } else if (i % 2 == 1 && j % 2 == 1) {
                    idx = 1;
                } else if (i % 4 == 2 && j % 4 == 2) {
                    idx = 2;
                } else if ((i % 4 == 0 && j % 2 == 1) || (i % 2 == 1 && j % 4 == 0)) {
                    idx = 3;
                } else if ((i % 4 == 0 && j % 4 == 2) || (i % 4 == 2 && j % 4 == 0)) {
                    idx = 4;
                } else {
                    idx = 5;
                }
                dq8_[list][qp][pos] = (scaling8_[list][pos] * norm_adjust_8x8[m][idx]) << shift;
            }
        }
    }
    dequant_valid_ = true;
}

PicPtr Decoder::new_picture() {
    auto pic = std::make_shared<Picture>();
    pic->uid = next_uid_++;
    if (next_uid_ > 0x3fffffff) {
        next_uid_ = 1;
    }
    pic->mb_width = mb_width_;
    pic->mb_height = mb_height_;
    pic->width = mb_width_ * 16;
    pic->height = mb_height_ * 16;
    pic->stride[0] = pic->width;
    pic->stride[1] = pic->stride[2] = pic->width / 2;
    pic->plane[0].assign(static_cast<std::size_t>(pic->width) * pic->height, 0);
    pic->plane[1].assign(static_cast<std::size_t>(pic->width / 2) * (pic->height / 2), 128);
    pic->plane[2].assign(static_cast<std::size_t>(pic->width / 2) * (pic->height / 2), 128);
    const std::size_t n4 = static_cast<std::size_t>(mb_count_) * 16;
    for (int l = 0; l < 2; ++l) {
        pic->mv[l].assign(n4, Mv{});
        pic->ref_idx[l].assign(n4, -1);
        pic->ref_uid[l].assign(n4, -1);
    }
    pic->mb_intra.assign(static_cast<std::size_t>(mb_count_), 1);
    pic->crop_left = sps_active_.crop_left;
    pic->crop_right = sps_active_.crop_right;
    pic->crop_top = sps_active_.crop_top;
    pic->crop_bottom = sps_active_.crop_bottom;
    pic->sar_num = sps_active_.sar_num;
    pic->sar_den = sps_active_.sar_den;
    return pic;
}

void Decoder::compute_poc(const SliceHeader &sh, Picture &pic) {
    const Sps &sps = sps_active_;
    if (sps.poc_type == 0) {
        int prev_msb;
        int prev_lsb;
        if (sh.idr) {
            prev_msb = 0;
            prev_lsb = 0;
        } else if (prev_ref_mmco5_) {
            prev_msb = 0;
            prev_lsb = prev_ref_top_poc_after_mmco5_;
        } else {
            prev_msb = prev_poc_msb_;
            prev_lsb = prev_poc_lsb_;
        }
        const int max_lsb = 1 << sps.log2_max_poc_lsb;
        const int lsb = sh.poc_lsb;
        if (lsb < prev_lsb && prev_lsb - lsb >= max_lsb / 2) {
            poc_msb_ = prev_msb + max_lsb;
        } else if (lsb > prev_lsb && lsb - prev_lsb > max_lsb / 2) {
            poc_msb_ = prev_msb - max_lsb;
        } else {
            poc_msb_ = prev_msb;
        }
        pic.top_poc = poc_msb_ + lsb;
        pic.bottom_poc = pic.top_poc + sh.delta_poc_bottom;
    } else {
        if (sh.idr) {
            frame_num_offset_ = 0;
        } else {
            const int prev_offset = prev_pic_mmco5_ ? 0 : prev_frame_num_offset_;
            frame_num_offset_ = prev_frame_num_ > sh.frame_num ? prev_offset + max_frame_num_ : prev_offset;
        }
        if (sps.poc_type == 1) {
            const int n = sps.num_ref_frames_in_poc_cycle;
            int abs_frame_num = n != 0 ? frame_num_offset_ + sh.frame_num : 0;
            if (sh.nal_ref_idc == 0 && abs_frame_num > 0) {
                --abs_frame_num;
            }
            int expected = 0;
            if (abs_frame_num > 0) {
                int delta_cycle = 0;
                for (int i = 0; i < n; ++i) {
                    delta_cycle += sps.offset_for_ref_frame[static_cast<std::size_t>(i)];
                }
                const int cycle = (abs_frame_num - 1) / n;
                const int in_cycle = (abs_frame_num - 1) % n;
                expected = cycle * delta_cycle;
                for (int i = 0; i <= in_cycle; ++i) {
                    expected += sps.offset_for_ref_frame[static_cast<std::size_t>(i)];
                }
            }
            if (sh.nal_ref_idc == 0) {
                expected += sps.offset_for_non_ref_pic;
            }
            pic.top_poc = expected + sh.delta_poc[0];
            pic.bottom_poc = pic.top_poc + sps.offset_for_top_to_bottom_field + sh.delta_poc[1];
        } else {
            int t;
            if (sh.idr) {
                t = 0;
            } else if (sh.nal_ref_idc == 0) {
                t = 2 * (frame_num_offset_ + sh.frame_num) - 1;
            } else {
                t = 2 * (frame_num_offset_ + sh.frame_num);
            }
            pic.top_poc = t;
            pic.bottom_poc = t;
        }
    }
    pic.poc = std::min(pic.top_poc, pic.bottom_poc);
}

void Decoder::sliding_window() {
    const int max_refs = std::max(sps_active_.max_num_ref_frames, 1);
    while (true) {
        int count = 0;
        Picture *oldest = nullptr;
        for (auto &p : dpb_) {
            if (p->short_ref || p->long_ref) {
                ++count;
            }
            if (p->short_ref && (oldest == nullptr || p->frame_num_wrap < oldest->frame_num_wrap)) {
                oldest = p.get();
            }
        }
        if (count < max_refs || oldest == nullptr) {
            break;
        }
        oldest->short_ref = false;
    }
}

void Decoder::handle_frame_num_gap(const SliceHeader &sh) {
    if (sh.idr || sh.frame_num == prev_ref_frame_num_ || sh.frame_num == (prev_ref_frame_num_ + 1) % max_frame_num_) {
        return;
    }
    int start = (prev_ref_frame_num_ + 1) % max_frame_num_;
    int gap = (sh.frame_num - start + max_frame_num_) % max_frame_num_;
    const int keep = std::max(sps_active_.max_num_ref_frames, 1);
    if (gap > keep) {
        start = (sh.frame_num - keep + max_frame_num_) % max_frame_num_;
        gap = keep;
    }
    Picture *source = nullptr;
    for (auto &p : dpb_) {
        if ((p->short_ref || p->long_ref) && (source == nullptr || p->uid > source->uid)) {
            source = p.get();
        }
    }
    for (int i = 0; i < gap; ++i) {
        const int fn = (start + i) % max_frame_num_;
        for (auto &p : dpb_) {
            if (p->short_ref) {
                p->frame_num_wrap = p->frame_num > fn ? p->frame_num - max_frame_num_ : p->frame_num;
            }
        }
        sliding_window();
        PicPtr pic = new_picture();
        if (source != nullptr) {
            for (int c = 0; c < 3; ++c) {
                pic->plane[c] = source->plane[c];
            }
        }
        pic->frame_num = fn;
        pic->frame_num_wrap = fn;
        pic->short_ref = true;
        pic->non_existing = true;
        const int prev_offset = prev_pic_mmco5_ ? 0 : prev_frame_num_offset_;
        const int offset = prev_frame_num_ > fn ? prev_offset + max_frame_num_ : prev_offset;
        pic->top_poc = pic->bottom_poc = pic->poc = 2 * (offset + fn);
        prev_frame_num_offset_ = offset;
        prev_frame_num_ = fn;
        prev_pic_mmco5_ = false;
        prev_ref_frame_num_ = fn;
        dpb_.push_back(pic);
        source = pic.get();
    }
    prune_dpb();
}

int Decoder::start_picture(const SliceHeader &sh, std::int64_t pts) {
    if (sh.idr) {
        have_idr_ = true;
    }
    if (!sh.idr) {
        handle_frame_num_gap(sh);
    }
    cur_ = new_picture();
    cur_->frame_num = sh.frame_num;
    cur_->idr = sh.idr;
    cur_->pts = pts;
    compute_poc(sh, *cur_);
    for (auto &m : mb_info_) {
        m.slice = -1;
    }
    std::fill(ipred_.begin(), ipred_.end(), static_cast<std::int8_t>(2));
    slice_deblock_.clear();
    first_sh_ = sh;
    pic_open_ = true;
    pic_mbs_decoded_ = 0;
    return 0;
}

void Decoder::mark_references(const SliceHeader &sh) {
    Picture &cur = *cur_;
    if (sh.idr) {
        for (auto &p : dpb_) {
            p->short_ref = false;
            p->long_ref = false;
        }
        if (sh.long_term_reference) {
            cur.long_ref = true;
            cur.long_term_idx = 0;
            max_long_term_idx_ = 0;
        } else {
            cur.short_ref = true;
            max_long_term_idx_ = -1;
        }
        return;
    }
    for (auto &p : dpb_) {
        if (p->short_ref) {
            p->frame_num_wrap = p->frame_num > cur.frame_num ? p->frame_num - max_frame_num_ : p->frame_num;
        }
    }
    bool current_long = false;
    if (sh.adaptive_marking) {
        for (const Mmco &m : sh.mmcos) {
            switch (m.op) {
            case 1: {
                const int pic_num = cur.frame_num - (m.diff + 1);
                for (auto &p : dpb_) {
                    if (p->short_ref && p->frame_num_wrap == pic_num) {
                        p->short_ref = false;
                    }
                }
                break;
            }
            case 2:
                for (auto &p : dpb_) {
                    if (p->long_ref && p->long_term_idx == m.long_term_pic_num) {
                        p->long_ref = false;
                    }
                }
                break;
            case 3: {
                const int pic_num = cur.frame_num - (m.diff + 1);
                Picture *target = nullptr;
                for (auto &p : dpb_) {
                    if (p->short_ref && p->frame_num_wrap == pic_num) {
                        target = p.get();
                    }
                }
                for (auto &p : dpb_) {
                    if (p->long_ref && p->long_term_idx == m.long_term_idx && p.get() != target) {
                        p->long_ref = false;
                    }
                }
                if (target != nullptr) {
                    target->short_ref = false;
                    target->long_ref = true;
                    target->long_term_idx = m.long_term_idx;
                }
                break;
            }
            case 4:
                max_long_term_idx_ = m.max_long_term_idx_plus1 - 1;
                for (auto &p : dpb_) {
                    if (p->long_ref && p->long_term_idx > max_long_term_idx_) {
                        p->long_ref = false;
                    }
                }
                break;
            case 5:
                for (auto &p : dpb_) {
                    p->short_ref = false;
                    p->long_ref = false;
                }
                max_long_term_idx_ = -1;
                cur.mmco5 = true;
                break;
            case 6:
                for (auto &p : dpb_) {
                    if (p->long_ref && p->long_term_idx == m.long_term_idx) {
                        p->long_ref = false;
                    }
                }
                cur.long_ref = true;
                cur.long_term_idx = m.long_term_idx;
                current_long = true;
                break;
            default:
                break;
            }
        }
    } else {
        sliding_window();
    }
    if (!current_long) {
        cur.short_ref = true;
        if (sh.adaptive_marking) {
            const int max_refs = std::max(sps_active_.max_num_ref_frames, 1);
            int count = 0;
            for (auto &p : dpb_) {
                if (p.get() != &cur && (p->short_ref || p->long_ref)) {
                    ++count;
                }
            }
            if (count >= max_refs) {
                cur.short_ref = false;
                sliding_window();
                cur.short_ref = true;
            }
        }
    }
}

void Decoder::finish_picture() {
    if (!pic_open_ || !cur_) {
        pic_open_ = false;
        return;
    }
    Picture &cur = *cur_;
    Picture *conceal = ref_list_[0][0];
    if (conceal == &cur || conceal == nullptr || conceal->width != cur.width || conceal->height != cur.height) {
        conceal = nullptr;
        for (auto &p : dpb_) {
            if (p->width == cur.width && p->height == cur.height && (conceal == nullptr || p->uid > conceal->uid)) {
                conceal = p.get();
            }
        }
    }
    for (int addr = 0; addr < mb_count_; ++addr) {
        if (mb_info_[static_cast<std::size_t>(addr)].slice >= 0) {
            continue;
        }
        const int mx = addr % mb_width_;
        const int my = addr / mb_width_;
        if (conceal != nullptr) {
            for (int c = 0; c < 3; ++c) {
                const int size = c == 0 ? 16 : 8;
                const int stride = cur.stride[c];
                for (int y = 0; y < size; ++y) {
                    const std::size_t off = static_cast<std::size_t>(my * size + y) * stride + mx * size;
                    std::memcpy(cur.plane[c].data() + off, conceal->plane[c].data() + off, static_cast<std::size_t>(size));
                }
            }
        }
    }
    deblock_picture();
    const SliceHeader &sh = first_sh_;
    dpb_.push_back(cur_);
    if (sh.nal_ref_idc != 0) {
        mark_references(sh);
    }
    if (cur.mmco5) {
        const int temp = std::min(cur.top_poc, cur.bottom_poc);
        cur.top_poc -= temp;
        cur.bottom_poc -= temp;
        cur.poc = 0;
    }
    prev_pic_mmco5_ = cur.mmco5;
    prev_frame_num_offset_ = cur.mmco5 ? 0 : frame_num_offset_;
    prev_frame_num_ = cur.mmco5 ? 0 : cur.frame_num;
    if (sh.nal_ref_idc != 0) {
        prev_ref_mmco5_ = cur.mmco5;
        prev_poc_msb_ = poc_msb_;
        prev_poc_lsb_ = sh.poc_lsb;
        prev_ref_top_poc_after_mmco5_ = cur.top_poc;
        prev_ref_frame_num_ = cur.mmco5 ? 0 : cur.frame_num;
        if (cur.mmco5) {
            cur.frame_num = 0;
        }
    }
    output_ready(cur_, cur.idr || cur.mmco5);
    pic_open_ = false;
    cur_.reset();
    for (auto &l : ref_list_) {
        for (auto &p : l) {
            p = nullptr;
        }
    }
    prune_dpb();
}

void Decoder::prune_dpb() {
    dpb_.erase(std::remove_if(dpb_.begin(), dpb_.end(),
                              [](const PicPtr &p) { return !p->short_ref && !p->long_ref && !p->waiting_output; }),
               dpb_.end());
}

void Decoder::bump(bool all) {
    while (true) {
        Picture *best = nullptr;
        PicPtr best_ptr;
        int waiting = 0;
        for (auto &p : dpb_) {
            if (p->waiting_output) {
                ++waiting;
                if (best == nullptr || p->poc < best->poc) {
                    best = p.get();
                    best_ptr = p;
                }
            }
        }
        if (best == nullptr || (!all && waiting <= reorder_depth_)) {
            break;
        }
        if (output_gate_ && best->poc < last_output_poc_ && reorder_depth_ < 16) {
            ++reorder_depth_;
            if (!all && waiting <= reorder_depth_) {
                break;
            }
        }
        best->waiting_output = false;
        last_output_poc_ = best->poc;
        output_gate_ = true;
        output_.push_back(best_ptr);
    }
    if (all) {
        output_gate_ = false;
    }
    prune_dpb();
}

void Decoder::output_ready(const PicPtr &pic, bool flush_before) {
    if (flush_before) {
        pic->waiting_output = false;
        bump(true);
    }
    pic->waiting_output = !pic->non_existing;
    bump(false);
    int waiting = 0;
    for (auto &p : dpb_) {
        waiting += p->waiting_output ? 1 : 0;
    }
    if (dpb_.size() > 20) {
        int saved = reorder_depth_;
        reorder_depth_ = std::max(0, waiting - 1 - static_cast<int>(dpb_.size() - 20));
        bump(false);
        reorder_depth_ = saved;
    }
}

void Decoder::finish_pending() {
    if (pic_open_) {
        finish_picture();
    }
}

void Decoder::flush_output() { bump(true); }

PicPtr Decoder::pop_output() {
    if (output_.empty()) {
        return nullptr;
    }
    PicPtr p = output_.front();
    output_.pop_front();
    return p;
}

int Decoder::build_ref_lists(const SliceHeader &sh) {
    ref_count_[0] = ref_count_[1] = 0;
    if (sh.slice_type == SLICE_I) {
        return 0;
    }
    std::vector<Picture *> st;
    std::vector<Picture *> lt;
    for (auto &p : dpb_) {
        if (p.get() == cur_.get()) {
            continue;
        }
        if (p->short_ref) {
            p->frame_num_wrap = p->frame_num > sh.frame_num ? p->frame_num - max_frame_num_ : p->frame_num;
            st.push_back(p.get());
        } else if (p->long_ref) {
            lt.push_back(p.get());
        }
    }
    std::sort(lt.begin(), lt.end(), [](Picture *a, Picture *b) { return a->long_term_idx < b->long_term_idx; });
    std::vector<Picture *> init[2];
    if (sh.slice_type == SLICE_P) {
        std::sort(st.begin(), st.end(), [](Picture *a, Picture *b) { return a->frame_num_wrap > b->frame_num_wrap; });
        init[0] = st;
        init[0].insert(init[0].end(), lt.begin(), lt.end());
    } else {
        const int cur_poc = cur_->poc;
        std::vector<Picture *> before;
        std::vector<Picture *> after;
        for (Picture *p : st) {
            (p->poc < cur_poc ? before : after).push_back(p);
        }
        std::sort(before.begin(), before.end(), [](Picture *a, Picture *b) { return a->poc > b->poc; });
        std::sort(after.begin(), after.end(), [](Picture *a, Picture *b) { return a->poc < b->poc; });
        init[0] = before;
        init[0].insert(init[0].end(), after.begin(), after.end());
        init[0].insert(init[0].end(), lt.begin(), lt.end());
        init[1] = after;
        init[1].insert(init[1].end(), before.begin(), before.end());
        init[1].insert(init[1].end(), lt.begin(), lt.end());
        if (init[1].size() > 1 && init[0] == init[1]) {
            std::swap(init[1][0], init[1][1]);
        }
    }
    const int lists = sh.slice_type == SLICE_B ? 2 : 1;
    Picture *fallback = nullptr;
    for (int l = 0; l < lists; ++l) {
        const int n = sh.num_ref_idx[l];
        std::vector<Picture *> list(static_cast<std::size_t>(n) + 1, nullptr);
        for (int i = 0; i < n && i < static_cast<int>(init[l].size()); ++i) {
            list[static_cast<std::size_t>(i)] = init[l][static_cast<std::size_t>(i)];
        }
        if (sh.list_mod[l]) {
            int pred = sh.frame_num;
            int idx = 0;
            for (const auto &mod : sh.mods[l]) {
                if (idx >= n) {
                    break;
                }
                Picture *target = nullptr;
                if (mod.first < 2) {
                    const int diff = mod.second + 1;
                    int no_wrap;
                    if (mod.first == 0) {
                        no_wrap = pred - diff;
                        if (no_wrap < 0) {
                            no_wrap += max_frame_num_;
                        }
                    } else {
                        no_wrap = pred + diff;
                        if (no_wrap >= max_frame_num_) {
                            no_wrap -= max_frame_num_;
                        }
                    }
                    pred = no_wrap;
                    const int pic_num = no_wrap > sh.frame_num ? no_wrap - max_frame_num_ : no_wrap;
                    for (Picture *p : st) {
                        if (p->frame_num_wrap == pic_num) {
                            target = p;
                        }
                    }
                } else {
                    for (Picture *p : lt) {
                        if (p->long_term_idx == mod.second) {
                            target = p;
                        }
                    }
                }
                for (int c = n; c > idx; --c) {
                    list[static_cast<std::size_t>(c)] = list[static_cast<std::size_t>(c - 1)];
                }
                list[static_cast<std::size_t>(idx++)] = target;
                int nidx = idx;
                for (int c = idx; c <= n; ++c) {
                    if (list[static_cast<std::size_t>(c)] != target || target == nullptr) {
                        list[static_cast<std::size_t>(nidx++)] = list[static_cast<std::size_t>(c)];
                    }
                }
            }
        }
        for (int i = 0; i < n; ++i) {
            ref_list_[l][i] = list[static_cast<std::size_t>(i)];
            if (fallback == nullptr && list[static_cast<std::size_t>(i)] != nullptr) {
                fallback = list[static_cast<std::size_t>(i)];
            }
        }
        ref_count_[l] = n;
    }
    if (fallback == nullptr) {
        for (auto &p : dpb_) {
            if (p.get() != cur_.get() && p->width == cur_->width && p->height == cur_->height) {
                fallback = p.get();
            }
        }
    }
    if (fallback == nullptr) {
        fallback = cur_.get();
    }
    for (int l = 0; l < lists; ++l) {
        for (int i = 0; i < ref_count_[l]; ++i) {
            if (ref_list_[l][i] == nullptr) {
                ref_list_[l][i] = fallback;
            }
        }
    }
    return 0;
}

void Decoder::setup_slice_tables(const SliceHeader &sh) {
    weight_mode_ = 0;
    if (sh.slice_type == SLICE_P && pps_.weighted_pred) {
        weight_mode_ = 1;
    } else if (sh.slice_type == SLICE_B) {
        weight_mode_ = pps_.weighted_bipred_idc;
    }
    if (sh.slice_type != SLICE_B) {
        return;
    }
    const int cur_poc = cur_->poc;
    if (weight_mode_ == 2) {
        for (int i = 0; i < ref_count_[0]; ++i) {
            for (int j = 0; j < ref_count_[1]; ++j) {
                const Picture *p0 = ref_list_[0][i];
                const Picture *p1 = ref_list_[1][j];
                int w = 32;
                const int td = clip3(-128, 127, p1->poc - p0->poc);
                if (td != 0 && !p0->long_ref && !p1->long_ref) {
                    const int tb = clip3(-128, 127, cur_poc - p0->poc);
                    const int tx = (16384 + std::abs(td / 2)) / td;
                    const int dsf = clip3(-1024, 1023, (tb * tx + 32) >> 6);
                    if ((dsf >> 2) >= -64 && (dsf >> 2) <= 128) {
                        w = 64 - (dsf >> 2);
                    }
                }
                implicit_w_[i][j] = w;
            }
        }
    }
    if (!sh.direct_spatial) {
        const Picture *p1 = ref_list_[1][0];
        for (int i = 0; i < ref_count_[0]; ++i) {
            const Picture *p0 = ref_list_[0][i];
            const int td = clip3(-128, 127, p1->poc - p0->poc);
            if (td == 0 || p0->long_ref) {
                dist_scale_[i] = 9999;
            } else {
                const int tb = clip3(-128, 127, cur_poc - p0->poc);
                const int tx = (16384 + std::abs(td / 2)) / td;
                dist_scale_[i] = clip3(-1024, 1023, (tb * tx + 32) >> 6);
            }
        }
    }
    col_short_term_ = !ref_list_[1][0]->long_ref;
}

}
