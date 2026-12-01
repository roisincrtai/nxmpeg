#include "decoders/h264/h264_dec.hpp"

#include "libnxutil/error.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace nx::h264 {

namespace {

constexpr int SIG_CAT_OFFSET[6] = {0, 15, 29, 44, 47, 0};
constexpr int ABS_CAT_OFFSET[6] = {0, 10, 20, 30, 39, 0};

struct PartRect {
    int x;
    int y;
    int w;
    int h;
};

PartRect mb_part_rect(int shape, int idx) {
    switch (shape) {
    case 1:
        return {0, idx * 2, 4, 2};
    case 2:
        return {idx * 2, 0, 2, 4};
    default:
        return {0, 0, 4, 4};
    }
}

PartRect sub_part_rect(int b8, int sub_shape, int idx) {
    const int ox = (b8 & 1) * 2;
    const int oy = (b8 >> 1) * 2;
    switch (sub_shape) {
    case 1:
        return {ox, oy + idx, 2, 1};
    case 2:
        return {ox + idx, oy, 1, 2};
    case 3:
        return {ox + (idx & 1), oy + (idx >> 1), 1, 1};
    default:
        return {ox, oy, 2, 2};
    }
}

int sub_part_count(int sub_shape) { return sub_shape == 0 ? 1 : (sub_shape == 3 ? 4 : 2); }

constexpr int B_MB_SHAPE[23] = {0, 0, 0, 0, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 3};
constexpr int B_MB_PRED[23][2] = {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {1, 1}, {1, 1}, {2, 2}, {2, 2},
                                  {1, 2}, {1, 2}, {2, 1}, {2, 1}, {1, 3}, {1, 3}, {2, 3}, {2, 3},
                                  {3, 1}, {3, 1}, {3, 2}, {3, 2}, {3, 3}, {3, 3}, {0, 0}};
constexpr int B_SUB_SHAPE[13] = {0, 0, 0, 0, 1, 2, 1, 2, 1, 2, 3, 3, 3};
constexpr int B_SUB_PRED[13] = {0, 1, 2, 3, 1, 1, 2, 2, 3, 3, 1, 2, 3};

inline int min_positive(int a, int b) { return (a >= 0 && b >= 0) ? std::min(a, b) : std::max(a, b); }

inline int median3(int a, int b, int c) { return std::max(std::min(a, b), std::min(std::max(a, b), c)); }

}

bool Decoder::mb_available(int mx, int my) const {
    if (mx < 0 || my < 0 || mx >= mb_width_ || my >= mb_height_) {
        return false;
    }
    return mb_info_[static_cast<std::size_t>(my * mb_width_ + mx)].slice == slice_num_;
}

int Decoder::decode_slice_data(BitReader &br) {
    qp_ = sh_.qp;
    last_qp_delta_ = 0;
    if (pps_.cabac) {
        return decode_slice_cabac(br);
    }
    return decode_slice_cavlc(br);
}

void Decoder::init_cabac_contexts() {
    const int table = sh_.slice_type == SLICE_I ? 0 : sh_.cabac_init_idc + 1;
    const int qp = clip3(0, 51, sh_.qp);
    for (int i = 0; i < 460; ++i) {
        const int m = cabac_init_mn[table][i][0];
        const int n = cabac_init_mn[table][i][1];
        const int pre = clip3(1, 126, ((m * qp) >> 4) + n);
        if (pre <= 63) {
            ctx_[i] = static_cast<std::uint8_t>((63 - pre) << 1);
        } else {
            ctx_[i] = static_cast<std::uint8_t>(((pre - 64) << 1) | 1);
        }
    }
}

void Decoder::begin_mb(MbWork &w, int addr) {
    w.addr = addr;
    w.x = addr % mb_width_;
    w.y = addr / mb_width_;
    w.kind = MB_I4x4;
    w.mb_type = 0;
    w.intra = false;
    w.part = 0;
    w.cbp = 0;
    w.t8x8 = false;
    w.qp_delta = 0;
    w.luma_coded = 0;
    w.chroma_coded[0] = w.chroma_coded[1] = 0;
    w.chroma_dc_coded[0] = w.chroma_dc_coded[1] = false;
    w.luma_dc_coded = false;
    w.chroma_mode = 0;
    for (int i = 0; i < 4; ++i) {
        w.pred[i] = 0;
        w.sub_type[i] = 0;
        w.sub_shape[i] = 0;
        w.sub_direct[i] = false;
        w.ref[0][i] = w.ref[1][i] = -1;
    }
    std::memset(w.mvd, 0, sizeof(w.mvd));
    const int base = w.y * 4 * w4_ + w.x * 4;
    for (int r = 0; r < 4; ++r) {
        const std::size_t g = static_cast<std::size_t>(base + r * w4_);
        std::memset(&nnz_[g], 0, 4);
        for (int l = 0; l < 2; ++l) {
            std::memset(&mvd_abs_[l][0][g], 0, 4);
            std::memset(&mvd_abs_[l][1][g], 0, 4);
            std::fill_n(&cur_->ref_idx[l][g], 4, static_cast<std::int8_t>(-1));
        }
    }
    const std::size_t c = static_cast<std::size_t>(w.addr) * 4;
    std::memset(&nnz_c_[0][c], 0, 4);
    std::memset(&nnz_c_[1][c], 0, 4);
}

void Decoder::store_mvd(int list, int bx, int by, int bw, int bh, Mv mvd) {
    const std::uint8_t ax = static_cast<std::uint8_t>(std::min(std::abs(static_cast<int>(mvd.x)), 255));
    const std::uint8_t ay = static_cast<std::uint8_t>(std::min(std::abs(static_cast<int>(mvd.y)), 255));
    for (int y = by; y < by + bh; ++y) {
        for (int x = bx; x < bx + bw; ++x) {
            const std::size_t g = static_cast<std::size_t>((work_y_ * 4 + y) * w4_ + work_x_ * 4 + x);
            mvd_abs_[list][0][g] = ax;
            mvd_abs_[list][1][g] = ay;
        }
    }
}

int Decoder::decode_slice_cabac(BitReader &br) {
    br.align();
    const std::size_t byte = br.pos() / 8;
    if (byte >= rbsp_.size()) {
        return ERROR_INVALIDDATA;
    }
    cabac_data_ = br.data() + byte;
    cabac_size_ = rbsp_.size() - byte;
    cabac_.init(cabac_data_, cabac_size_);
    init_cabac_contexts();
    MbWork &w = work_;
    int addr = sh_.first_mb;
    while (true) {
        if (addr >= mb_count_ || mb_info_[static_cast<std::size_t>(addr)].slice >= 0) {
            return ERROR_INVALIDDATA;
        }
        begin_mb(w, addr);
        work_x_ = w.x;
        work_y_ = w.y;
        bool skipped = false;
        if (sh_.slice_type != SLICE_I) {
            skipped = cabac_skip_flag(addr);
        }
        if (skipped) {
            w.kind = sh_.slice_type == SLICE_B ? MB_BSKIP : MB_PSKIP;
            last_qp_delta_ = 0;
        } else {
            const int r = cabac_mb(w);
            if (r < 0) {
                return r;
            }
        }
        const int r = finish_mb_parse(w);
        if (r < 0) {
            return r;
        }
        if (cabac_.overrun()) {
            return ERROR_INVALIDDATA;
        }
        if (cabac_.terminate()) {
            break;
        }
        ++addr;
    }
    return 0;
}

bool Decoder::cabac_skip_flag(int addr) {
    const int mx = addr % mb_width_;
    const int my = addr / mb_width_;
    int inc = 0;
    if (mb_available(mx - 1, my) && !mb_info_[static_cast<std::size_t>(addr - 1)].skip) {
        ++inc;
    }
    if (mb_available(mx, my - 1) && !mb_info_[static_cast<std::size_t>(addr - mb_width_)].skip) {
        ++inc;
    }
    const int base = sh_.slice_type == SLICE_B ? 24 : 11;
    return cabac_.decision(ctx_[base + inc]) != 0;
}

int Decoder::cabac_mb_type_i(int offset, bool neighbours) {
    int b0;
    if (neighbours) {
        int inc = 0;
        if (mb_available(work_x_ - 1, work_y_)) {
            const auto &n = mb_info_[static_cast<std::size_t>(work_y_ * mb_width_ + work_x_ - 1)];
            inc += (n.kind != MB_I4x4 && n.kind != MB_I8x8) ? 1 : 0;
        }
        if (mb_available(work_x_, work_y_ - 1)) {
            const auto &n = mb_info_[static_cast<std::size_t>((work_y_ - 1) * mb_width_ + work_x_)];
            inc += (n.kind != MB_I4x4 && n.kind != MB_I8x8) ? 1 : 0;
        }
        b0 = cabac_.decision(ctx_[3 + inc]);
    } else {
        b0 = cabac_.decision(ctx_[offset]);
    }
    if (!b0) {
        return 0;
    }
    if (cabac_.terminate()) {
        return 25;
    }
    const int luma = cabac_.decision(ctx_[offset + (neighbours ? 3 : 1)]);
    int chroma = cabac_.decision(ctx_[offset + (neighbours ? 4 : 2)]);
    if (chroma) {
        chroma = 1 + cabac_.decision(ctx_[offset + (neighbours ? 5 : 2)]);
    }
    const int p0 = cabac_.decision(ctx_[offset + (neighbours ? 6 : 3)]);
    const int p1 = cabac_.decision(ctx_[offset + (neighbours ? 7 : 3)]);
    return 1 + (p0 * 2 + p1) + 4 * chroma + 12 * luma;
}

int Decoder::cabac_ref_idx(int list, int bx, int by, const MbWork &w) {
    auto cond = [&](int nbx, int nby) -> int {
        if (nbx >= 0 && nby >= 0) {
            const int q = (nby >> 1) * 2 + (nbx >> 1);
            if (w.sub_direct[q]) {
                return 0;
            }
            const std::size_t g = static_cast<std::size_t>((w.y * 4 + nby) * w4_ + w.x * 4 + nbx);
            return cur_->ref_idx[list][g] > 0 ? 1 : 0;
        }
        const int mx = w.x + (nbx < 0 ? -1 : 0);
        const int my = w.y + (nby < 0 ? -1 : 0);
        if (!mb_available(mx, my)) {
            return 0;
        }
        const auto &n = mb_info_[static_cast<std::size_t>(my * mb_width_ + mx)];
        if (n.skip || n.intra) {
            return 0;
        }
        const int lx = nbx < 0 ? 3 : nbx;
        const int ly = nby < 0 ? 3 : nby;
        if ((n.direct_mask >> ((ly >> 1) * 2 + (lx >> 1))) & 1) {
            return 0;
        }
        const std::size_t g = static_cast<std::size_t>((my * 4 + ly) * w4_ + mx * 4 + lx);
        return cur_->ref_idx[list][g] > 0 ? 1 : 0;
    };
    const int inc = cond(bx - 1, by) + 2 * cond(bx, by - 1);
    if (!cabac_.decision(ctx_[54 + inc])) {
        return 0;
    }
    int ref = 1;
    int ctx = 58;
    while (cabac_.decision(ctx_[ctx])) {
        ctx = 59;
        if (++ref > 32) {
            return -1;
        }
    }
    return ref;
}

int Decoder::cabac_mvd(int comp, int abs_sum) {
    const int base = comp ? 47 : 40;
    const int inc = abs_sum < 3 ? 0 : (abs_sum > 32 ? 2 : 1);
    if (!cabac_.decision(ctx_[base + inc])) {
        return 0;
    }
    int prefix = 1;
    while (prefix < 9 && cabac_.decision(ctx_[base + (prefix < 4 ? prefix + 2 : 6)])) {
        ++prefix;
    }
    int value = prefix;
    if (prefix >= 9) {
        int k = 3;
        while (cabac_.bypass()) {
            value += 1 << k;
            if (++k > 24) {
                return 0;
            }
        }
        while (k-- > 0) {
            value += cabac_.bypass() << k;
        }
    }
    return cabac_.bypass() ? -value : value;
}

int Decoder::cbf_ctx_luma(int bx, int by, bool intra_cur, int cat_offset, const MbWork &w) {
    auto cond = [&](int nbx, int nby) -> int {
        if (nbx >= 0 && nby >= 0) {
            const std::size_t g = static_cast<std::size_t>((w.y * 4 + nby) * w4_ + w.x * 4 + nbx);
            return nnz_[g] != 0 ? 1 : 0;
        }
        const int mx = w.x + (nbx < 0 ? -1 : 0);
        const int my = w.y + (nby < 0 ? -1 : 0);
        if (!mb_available(mx, my)) {
            return intra_cur ? 1 : 0;
        }
        const auto &n = mb_info_[static_cast<std::size_t>(my * mb_width_ + mx)];
        if (n.kind == MB_IPCM) {
            return 1;
        }
        const int lx = nbx < 0 ? 3 : nbx;
        const int ly = nby < 0 ? 3 : nby;
        const std::size_t g = static_cast<std::size_t>((my * 4 + ly) * w4_ + mx * 4 + lx);
        return nnz_[g] != 0 ? 1 : 0;
    };
    return 85 + cat_offset + cond(bx - 1, by) + 2 * cond(bx, by - 1);
}

int Decoder::cabac_residual_block(int cat, int ctx_cbf, int max_coeff, std::int32_t *levels) {
    if (cat != 5) {
        if (!cabac_.decision(ctx_[ctx_cbf])) {
            return 0;
        }
    }
    int idx[64];
    int n = 0;
    const int sig_base = cat == 5 ? 402 : 105 + SIG_CAT_OFFSET[cat];
    const int last_base = cat == 5 ? 417 : 166 + SIG_CAT_OFFSET[cat];
    const int abs_base = cat == 5 ? 426 : 227 + ABS_CAT_OFFSET[cat];
    bool ended = false;
    for (int i = 0; i < max_coeff - 1; ++i) {
        int sinc;
        int linc;
        if (cat == 5) {
            sinc = sig_coeff_ctx_8x8_frame[i];
            linc = last_coeff_ctx_8x8[i];
        } else if (cat == 3) {
            sinc = linc = std::min(i, 2);
        } else {
            sinc = linc = i;
        }
        if (cabac_.decision(ctx_[sig_base + sinc])) {
            idx[n++] = i;
            if (cabac_.decision(ctx_[last_base + linc])) {
                ended = true;
                break;
            }
        }
    }
    if (!ended) {
        idx[n++] = max_coeff - 1;
    }
    std::memset(levels, 0, sizeof(std::int32_t) * static_cast<std::size_t>(max_coeff));
    int gt1 = 0;
    int eq1 = 0;
    const int gt1_cap = cat == 3 ? 3 : 4;
    for (int k = n - 1; k >= 0; --k) {
        const int inc0 = gt1 != 0 ? 0 : std::min(4, 1 + eq1);
        int m1 = 0;
        if (cabac_.decision(ctx_[abs_base + inc0])) {
            const int inc = 5 + std::min(gt1_cap, gt1);
            m1 = 1;
            while (m1 < 14 && cabac_.decision(ctx_[abs_base + inc])) {
                ++m1;
            }
            if (m1 == 14) {
                int kk = 0;
                int suffix = 0;
                while (cabac_.bypass()) {
                    suffix += 1 << kk;
                    if (++kk > 24) {
                        return -1;
                    }
                }
                while (kk-- > 0) {
                    suffix += cabac_.bypass() << kk;
                }
                m1 += suffix;
            }
        }
        const int abs_level = m1 + 1;
        if (abs_level == 1) {
            ++eq1;
        } else {
            ++gt1;
        }
        levels[idx[k]] = cabac_.bypass() ? -abs_level : abs_level;
    }
    return n;
}

int Decoder::cabac_residual(MbWork &w) {
    std::int32_t levels[64];
    const bool intra = w.intra;
    const int list_y = intra ? 0 : 3;
    const int qp = qp_;
    if (w.kind == MB_I16x16) {
        int inc = 0;
        const int a = w.y * mb_width_ + w.x - 1;
        const int b = (w.y - 1) * mb_width_ + w.x;
        inc += mb_available(w.x - 1, w.y) ? (mb_info_[static_cast<std::size_t>(a)].cbf_dc & 1) : 1;
        inc += 2 * (mb_available(w.x, w.y - 1) ? (mb_info_[static_cast<std::size_t>(b)].cbf_dc & 1) : 1);
        const int n = cabac_residual_block(0, 85 + inc, 16, levels);
        if (n < 0) {
            return ERROR_INVALIDDATA;
        }
        if (n > 0) {
            w.luma_dc_coded = true;
            luma_dc_transform(w, levels, qp, list_y);
        }
        if (w.cbp & 15) {
            for (int blk = 0; blk < 16; ++blk) {
                const int bx = block_x(blk);
                const int by = block_y(blk);
                const int c = cabac_residual_block(1, cbf_ctx_luma(bx, by, true, 4, w), 15, levels);
                if (c < 0) {
                    return ERROR_INVALIDDATA;
                }
                const std::size_t g = static_cast<std::size_t>((w.y * 4 + by) * w4_ + w.x * 4 + bx);
                nnz_[g] = static_cast<std::uint8_t>(c);
                if (c > 0) {
                    const std::int32_t dc = (w.luma_coded >> blk) & 1 ? w.coef[blk][0] : 0;
                    dequant_block4(w.coef[blk], levels, 1, 15, list_y, qp);
                    w.coef[blk][0] = dc;
                    w.luma_coded |= 1u << blk;
                }
            }
        }
    } else if (!w.t8x8) {
        for (int b8 = 0; b8 < 4; ++b8) {
            if (!((w.cbp >> b8) & 1)) {
                continue;
            }
            for (int s = 0; s < 4; ++s) {
                const int blk = b8 * 4 + s;
                const int bx = block_x(blk);
                const int by = block_y(blk);
                const int c = cabac_residual_block(2, cbf_ctx_luma(bx, by, intra, 8, w), 16, levels);
                if (c < 0) {
                    return ERROR_INVALIDDATA;
                }
                const std::size_t g = static_cast<std::size_t>((w.y * 4 + by) * w4_ + w.x * 4 + bx);
                nnz_[g] = static_cast<std::uint8_t>(c);
                if (c > 0) {
                    dequant_block4(w.coef[blk], levels, 0, 16, list_y, qp);
                    w.luma_coded |= 1u << blk;
                }
            }
        }
    } else {
        for (int b8 = 0; b8 < 4; ++b8) {
            if (!((w.cbp >> b8) & 1)) {
                continue;
            }
            const int c = cabac_residual_block(5, 0, 64, levels);
            if (c < 0) {
                return ERROR_INVALIDDATA;
            }
            const int bx = (b8 & 1) * 2;
            const int by = (b8 >> 1) * 2;
            for (int s = 0; s < 4; ++s) {
                const std::size_t g = static_cast<std::size_t>((w.y * 4 + by + (s >> 1)) * w4_ + w.x * 4 + bx + (s & 1));
                nnz_[g] = static_cast<std::uint8_t>(c);
            }
            dequant_block8(w.coef8[b8], levels, intra ? 0 : 1, qp);
            w.luma_coded |= 0xfu << (b8 * 4);
        }
    }
    const int cbp_c = w.cbp >> 4;
    if (cbp_c != 0) {
        for (int p = 0; p < 2; ++p) {
            const int qpc = chroma_qp_table[clip3(0, 51, qp + pps_.chroma_qp_offset[p])];
            int inc = 0;
            const int a = w.y * mb_width_ + w.x - 1;
            const int b = (w.y - 1) * mb_width_ + w.x;
            inc += mb_available(w.x - 1, w.y) ? ((mb_info_[static_cast<std::size_t>(a)].cbf_dc >> (1 + p)) & 1) : (intra ? 1 : 0);
            inc += 2 * (mb_available(w.x, w.y - 1) ? ((mb_info_[static_cast<std::size_t>(b)].cbf_dc >> (1 + p)) & 1) : (intra ? 1 : 0));
            const int n = cabac_residual_block(3, 85 + 12 + inc, 4, levels);
            if (n < 0) {
                return ERROR_INVALIDDATA;
            }
            if (n > 0) {
                w.chroma_dc_coded[p] = true;
                chroma_dc_transform(w, p, levels, qpc, (intra ? 0 : 3) + 1 + p);
            }
        }
    }
    if (cbp_c == 2) {
        for (int p = 0; p < 2; ++p) {
            const int qpc = chroma_qp_table[clip3(0, 51, qp + pps_.chroma_qp_offset[p])];
            for (int b = 0; b < 4; ++b) {
                const int cx = b & 1;
                const int cy = b >> 1;
                auto cond = [&](int nx, int ny) -> int {
                    if (nx >= 0 && ny >= 0) {
                        return nnz_c_[p][static_cast<std::size_t>(w.addr * 4 + ny * 2 + nx)] != 0 ? 1 : 0;
                    }
                    const int mx = w.x + (nx < 0 ? -1 : 0);
                    const int my = w.y + (ny < 0 ? -1 : 0);
                    if (!mb_available(mx, my)) {
                        return intra ? 1 : 0;
                    }
                    const int naddr = my * mb_width_ + mx;
                    if (mb_info_[static_cast<std::size_t>(naddr)].kind == MB_IPCM) {
                        return 1;
                    }
                    const int lx = nx < 0 ? 1 : nx;
                    const int ly = ny < 0 ? 1 : ny;
                    return nnz_c_[p][static_cast<std::size_t>(naddr * 4 + ly * 2 + lx)] != 0 ? 1 : 0;
                };
                const int inc = cond(cx - 1, cy) + 2 * cond(cx, cy - 1);
                const int c = cabac_residual_block(4, 85 + 16 + inc, 15, levels);
                if (c < 0) {
                    return ERROR_INVALIDDATA;
                }
                nnz_c_[p][static_cast<std::size_t>(w.addr * 4 + b)] = static_cast<std::uint8_t>(c);
                if (c > 0) {
                    const std::int32_t dc = (w.chroma_coded[p] >> b) & 1 ? w.chroma[p][b][0] : 0;
                    dequant_block4(w.chroma[p][b], levels, 1, 15, (intra ? 0 : 3) + 1 + p, qpc);
                    w.chroma[p][b][0] = dc;
                    w.chroma_coded[p] |= 1u << b;
                }
            }
        }
    }
    return 0;
}

int Decoder::cabac_mb(MbWork &w) {
    int type;
    const int st = sh_.slice_type;
    bool intra_type = false;
    if (st == SLICE_I) {
        type = cabac_mb_type_i(3, true);
        intra_type = true;
    } else if (st == SLICE_P) {
        if (!cabac_.decision(ctx_[14])) {
            if (!cabac_.decision(ctx_[15])) {
                type = cabac_.decision(ctx_[16]) ? 3 : 0;
            } else {
                type = cabac_.decision(ctx_[17]) ? 1 : 2;
            }
        } else {
            type = cabac_mb_type_i(17, false);
            intra_type = true;
        }
    } else {
        int inc = 0;
        if (mb_available(w.x - 1, w.y)) {
            const auto &n = mb_info_[static_cast<std::size_t>(w.addr - 1)];
            inc += (n.kind != MB_BSKIP && n.kind != MB_BDIRECT) ? 1 : 0;
        }
        if (mb_available(w.x, w.y - 1)) {
            const auto &n = mb_info_[static_cast<std::size_t>(w.addr - mb_width_)];
            inc += (n.kind != MB_BSKIP && n.kind != MB_BDIRECT) ? 1 : 0;
        }
        if (!cabac_.decision(ctx_[27 + inc])) {
            type = 0;
        } else if (!cabac_.decision(ctx_[30])) {
            type = 1 + cabac_.decision(ctx_[32]);
        } else {
            const int b2 = cabac_.decision(ctx_[31]);
            const int b3 = cabac_.decision(ctx_[32]);
            const int b4 = cabac_.decision(ctx_[32]);
            const int b5 = cabac_.decision(ctx_[32]);
            if (!b2) {
                type = 3 + ((b3 << 2) | (b4 << 1) | b5);
            } else if (b3 && !b4 && b5) {
                type = cabac_mb_type_i(32, false);
                intra_type = true;
            } else if (b3 && b4 && b5) {
                type = 22;
            } else if (b3 && b4 && !b5) {
                type = 11;
            } else {
                const int b6 = cabac_.decision(ctx_[32]);
                type = 12 + ((b3 << 3) | (b4 << 2) | (b5 << 1) | b6);
            }
        }
    }
    w.mb_type = type;
    if (intra_type) {
        w.intra = true;
        if (type == 25) {
            w.kind = MB_IPCM;
            const std::size_t start = (cabac_.consumed_bits() + 7) / 8;
            if (start + 384 > cabac_size_) {
                return ERROR_INVALIDDATA;
            }
            std::memcpy(w.pcm, cabac_data_ + start, 384);
            cabac_data_ += start + 384;
            cabac_size_ -= start + 384;
            cabac_.init(cabac_data_, cabac_size_);
            last_qp_delta_ = 0;
            return 0;
        }
        if (type == 0) {
            w.kind = MB_I4x4;
            if (pps_.transform_8x8_mode) {
                int inc = 0;
                if (mb_available(w.x - 1, w.y) && mb_info_[static_cast<std::size_t>(w.addr - 1)].t8x8) {
                    ++inc;
                }
                if (mb_available(w.x, w.y - 1) && mb_info_[static_cast<std::size_t>(w.addr - mb_width_)].t8x8) {
                    ++inc;
                }
                w.t8x8 = cabac_.decision(ctx_[399 + inc]) != 0;
            }
            const int count = w.t8x8 ? 4 : 16;
            for (int i = 0; i < count; ++i) {
                int mode = -1;
                if (!cabac_.decision(ctx_[68])) {
                    mode = cabac_.decision(ctx_[69]);
                    mode |= cabac_.decision(ctx_[69]) << 1;
                    mode |= cabac_.decision(ctx_[69]) << 2;
                }
                if (w.t8x8) {
                    w.i8_modes[i] = static_cast<std::int8_t>(mode);
                } else {
                    w.i4_modes[i] = static_cast<std::int8_t>(mode);
                }
            }
            if (w.t8x8) {
                w.kind = MB_I8x8;
            }
        } else {
            w.kind = MB_I16x16;
            w.i16_mode = (type - 1) % 4;
            w.cbp = (((type - 1) / 4) % 3) << 4 | (type >= 13 ? 15 : 0);
        }
        int inc = 0;
        auto chroma_cond = [&](int mx, int my) {
            if (!mb_available(mx, my)) {
                return 0;
            }
            const auto &n = mb_info_[static_cast<std::size_t>(my * mb_width_ + mx)];
            return (n.intra && n.kind != MB_IPCM && n.chroma_mode != 0) ? 1 : 0;
        };
        inc = chroma_cond(w.x - 1, w.y) + chroma_cond(w.x, w.y - 1);
        int cm = 0;
        if (cabac_.decision(ctx_[64 + inc])) {
            cm = 1;
            if (cabac_.decision(ctx_[67])) {
                cm = 2;
                if (cabac_.decision(ctx_[67])) {
                    cm = 3;
                }
            }
        }
        w.chroma_mode = cm;
    } else if (st == SLICE_P) {
        w.kind = MB_P;
        if (type < 3) {
            w.part = type;
            const int parts = type == 0 ? 1 : 2;
            for (int p = 0; p < parts; ++p) {
                w.pred[p] = PRED_L0;
            }
            for (int p = 0; p < parts; ++p) {
                const PartRect r = mb_part_rect(w.part, p);
                int ref = 0;
                if (sh_.num_ref_idx[0] > 1) {
                    ref = cabac_ref_idx(0, r.x, r.y, w);
                    if (ref < 0 || ref >= ref_count_[0]) {
                        return ERROR_INVALIDDATA;
                    }
                }
                for (int y = r.y; y < r.y + r.h; ++y) {
                    for (int x = r.x; x < r.x + r.w; ++x) {
                        cur_->ref_idx[0][static_cast<std::size_t>((w.y * 4 + y) * w4_ + w.x * 4 + x)] = static_cast<std::int8_t>(ref);
                    }
                }
                for (int q = 0; q < 4; ++q) {
                    const int qx = (q & 1) * 2;
                    const int qy = (q >> 1) * 2;
                    if (qx >= r.x && qx < r.x + r.w && qy >= r.y && qy < r.y + r.h) {
                        w.ref[0][q] = ref;
                    }
                }
            }
            for (int p = 0; p < parts; ++p) {
                const PartRect r = mb_part_rect(w.part, p);
                Mv mvd;
                for (int comp = 0; comp < 2; ++comp) {
                    int sum = 0;
                    if (r.x > 0 || mb_available(w.x - 1, w.y)) {
                        sum += mvd_abs_[0][comp][static_cast<std::size_t>((w.y * 4 + r.y) * w4_ + w.x * 4 + r.x - 1)];
                    }
                    if (r.y > 0 || mb_available(w.x, w.y - 1)) {
                        sum += mvd_abs_[0][comp][static_cast<std::size_t>((w.y * 4 + r.y - 1) * w4_ + w.x * 4 + r.x)];
                    }
                    const int v = cabac_mvd(comp, sum);
                    if (v < -32768 || v > 32767) {
                        return ERROR_INVALIDDATA;
                    }
                    (comp ? mvd.y : mvd.x) = static_cast<std::int16_t>(v);
                }
                store_mvd(0, r.x, r.y, r.w, r.h, mvd);
                w.mvd[0][z_index(r.x, r.y)] = mvd;
            }
        } else {
            w.part = 3;
            for (int i = 0; i < 4; ++i) {
                int sub;
                if (cabac_.decision(ctx_[21])) {
                    sub = 0;
                } else if (!cabac_.decision(ctx_[22])) {
                    sub = 1;
                } else {
                    sub = cabac_.decision(ctx_[23]) ? 2 : 3;
                }
                w.sub_type[i] = sub;
                w.sub_shape[i] = sub;
                w.pred[i] = PRED_L0;
            }
            for (int i = 0; i < 4; ++i) {
                const int bx = (i & 1) * 2;
                const int by = (i >> 1) * 2;
                int ref = 0;
                if (sh_.num_ref_idx[0] > 1) {
                    ref = cabac_ref_idx(0, bx, by, w);
                    if (ref < 0 || ref >= ref_count_[0]) {
                        return ERROR_INVALIDDATA;
                    }
                }
                w.ref[0][i] = ref;
                for (int y = by; y < by + 2; ++y) {
                    for (int x = bx; x < bx + 2; ++x) {
                        cur_->ref_idx[0][static_cast<std::size_t>((w.y * 4 + y) * w4_ + w.x * 4 + x)] = static_cast<std::int8_t>(ref);
                    }
                }
            }
            for (int i = 0; i < 4; ++i) {
                for (int j = 0; j < sub_part_count(w.sub_shape[i]); ++j) {
                    const PartRect r = sub_part_rect(i, w.sub_shape[i], j);
                    Mv mvd;
                    for (int comp = 0; comp < 2; ++comp) {
                        int sum = 0;
                        if (r.x > 0 || mb_available(w.x - 1, w.y)) {
                            sum += mvd_abs_[0][comp][static_cast<std::size_t>((w.y * 4 + r.y) * w4_ + w.x * 4 + r.x - 1)];
                        }
                        if (r.y > 0 || mb_available(w.x, w.y - 1)) {
                            sum += mvd_abs_[0][comp][static_cast<std::size_t>((w.y * 4 + r.y - 1) * w4_ + w.x * 4 + r.x)];
                        }
                        const int v = cabac_mvd(comp, sum);
                        if (v < -32768 || v > 32767) {
                            return ERROR_INVALIDDATA;
                        }
                        (comp ? mvd.y : mvd.x) = static_cast<std::int16_t>(v);
                    }
                    store_mvd(0, r.x, r.y, r.w, r.h, mvd);
                    w.mvd[0][z_index(r.x, r.y)] = mvd;
                }
            }
        }
    } else {
        if (type == 0) {
            w.kind = MB_BDIRECT;
            for (int i = 0; i < 4; ++i) {
                w.sub_direct[i] = true;
            }
        } else {
            w.kind = MB_B;
            w.part = B_MB_SHAPE[type];
            if (w.part != 3) {
                const int parts = w.part == 0 ? 1 : 2;
                for (int p = 0; p < parts; ++p) {
                    w.pred[p] = B_MB_PRED[type][p];
                }
            } else {
                for (int i = 0; i < 4; ++i) {
                    int sub;
                    if (!cabac_.decision(ctx_[36])) {
                        sub = 0;
                    } else if (!cabac_.decision(ctx_[37])) {
                        sub = 1 + cabac_.decision(ctx_[39]);
                    } else if (!cabac_.decision(ctx_[38])) {
                        sub = 3 + (cabac_.decision(ctx_[39]) << 1);
                        sub += cabac_.decision(ctx_[39]);
                    } else if (cabac_.decision(ctx_[39])) {
                        sub = 11 + cabac_.decision(ctx_[39]);
                    } else {
                        sub = 7 + (cabac_.decision(ctx_[39]) << 1);
                        sub += cabac_.decision(ctx_[39]);
                    }
                    w.sub_type[i] = sub;
                    w.sub_shape[i] = B_SUB_SHAPE[sub];
                    w.pred[i] = B_SUB_PRED[sub];
                    w.sub_direct[i] = sub == 0;
                }
            }
            const int parts = w.part == 0 ? 1 : (w.part == 3 ? 4 : 2);
            for (int list = 0; list < 2; ++list) {
                for (int p = 0; p < parts; ++p) {
                    if (!(w.pred[p] & (1 << list))) {
                        continue;
                    }
                    const PartRect r = w.part == 3 ? sub_part_rect(p, 0, 0) : mb_part_rect(w.part, p);
                    int ref = 0;
                    if (sh_.num_ref_idx[list] > 1) {
                        ref = cabac_ref_idx(list, r.x, r.y, w);
                        if (ref < 0 || ref >= ref_count_[list]) {
                            return ERROR_INVALIDDATA;
                        }
                    }
                    for (int y = r.y; y < r.y + r.h; ++y) {
                        for (int x = r.x; x < r.x + r.w; ++x) {
                            cur_->ref_idx[list][static_cast<std::size_t>((w.y * 4 + y) * w4_ + w.x * 4 + x)] = static_cast<std::int8_t>(ref);
                        }
                    }
                    for (int q = 0; q < 4; ++q) {
                        const int qx = (q & 1) * 2;
                        const int qy = (q >> 1) * 2;
                        if (qx >= r.x && qx < r.x + r.w && qy >= r.y && qy < r.y + r.h) {
                            w.ref[list][q] = ref;
                        }
                    }
                }
            }
            for (int list = 0; list < 2; ++list) {
                for (int p = 0; p < parts; ++p) {
                    if (!(w.pred[p] & (1 << list))) {
                        continue;
                    }
                    const int count = w.part == 3 ? sub_part_count(w.sub_shape[p]) : 1;
                    for (int j = 0; j < count; ++j) {
                        const PartRect r = w.part == 3 ? sub_part_rect(p, w.sub_shape[p], j) : mb_part_rect(w.part, p);
                        Mv mvd;
                        for (int comp = 0; comp < 2; ++comp) {
                            int sum = 0;
                            if (r.x > 0 || mb_available(w.x - 1, w.y)) {
                                sum += mvd_abs_[list][comp][static_cast<std::size_t>((w.y * 4 + r.y) * w4_ + w.x * 4 + r.x - 1)];
                            }
                            if (r.y > 0 || mb_available(w.x, w.y - 1)) {
                                sum += mvd_abs_[list][comp][static_cast<std::size_t>((w.y * 4 + r.y - 1) * w4_ + w.x * 4 + r.x)];
                            }
                            const int v = cabac_mvd(comp, sum);
                            if (v < -32768 || v > 32767) {
                                return ERROR_INVALIDDATA;
                            }
                            (comp ? mvd.y : mvd.x) = static_cast<std::int16_t>(v);
                        }
                        store_mvd(list, r.x, r.y, r.w, r.h, mvd);
                        w.mvd[list][z_index(r.x, r.y)] = mvd;
                    }
                }
            }
        }
    }
    if (w.kind != MB_I16x16) {
        int cbp = 0;
        for (int b8 = 0; b8 < 4; ++b8) {
            auto cond = [&](bool inside, int inside_b8, int mx, int my, int other_b8) -> int {
                if (inside) {
                    return ((cbp >> inside_b8) & 1) ? 0 : 1;
                }
                if (!mb_available(mx, my)) {
                    return 0;
                }
                const auto &n = mb_info_[static_cast<std::size_t>(my * mb_width_ + mx)];
                if (n.kind == MB_IPCM) {
                    return 0;
                }
                return ((n.cbp >> other_b8) & 1) ? 0 : 1;
            };
            const int ca = cond((b8 & 1) != 0, b8 - 1, w.x - 1, w.y, b8 + 1);
            const int cb = cond(b8 >= 2, b8 - 2, w.x, w.y - 1, b8 + 2);
            if (cabac_.decision(ctx_[73 + ca + 2 * cb])) {
                cbp |= 1 << b8;
            }
        }
        auto ccond = [&](int mx, int my, int bin) -> int {
            if (!mb_available(mx, my)) {
                return 0;
            }
            const auto &n = mb_info_[static_cast<std::size_t>(my * mb_width_ + mx)];
            if (n.kind == MB_IPCM) {
                return 1;
            }
            const int c = n.cbp >> 4;
            return bin == 0 ? (c != 0 ? 1 : 0) : (c == 2 ? 1 : 0);
        };
        int inc = ccond(w.x - 1, w.y, 0) + 2 * ccond(w.x, w.y - 1, 0);
        if (cabac_.decision(ctx_[77 + inc])) {
            inc = ccond(w.x - 1, w.y, 1) + 2 * ccond(w.x, w.y - 1, 1);
            cbp |= (cabac_.decision(ctx_[81 + inc]) ? 2 : 1) << 4;
        }
        w.cbp = cbp;
        if ((cbp & 15) && pps_.transform_8x8_mode && !w.intra) {
            bool allowed = true;
            if (w.kind == MB_BDIRECT) {
                allowed = sps_active_.direct_8x8_inference;
            } else if (w.part == 3) {
                for (int i = 0; i < 4; ++i) {
                    if (w.sub_direct[i] ? !sps_active_.direct_8x8_inference : w.sub_shape[i] != 0) {
                        allowed = false;
                    }
                }
            }
            if (allowed) {
                int tinc = 0;
                if (mb_available(w.x - 1, w.y) && mb_info_[static_cast<std::size_t>(w.addr - 1)].t8x8) {
                    ++tinc;
                }
                if (mb_available(w.x, w.y - 1) && mb_info_[static_cast<std::size_t>(w.addr - mb_width_)].t8x8) {
                    ++tinc;
                }
                w.t8x8 = cabac_.decision(ctx_[399 + tinc]) != 0;
            }
        }
    }
    if (w.cbp != 0 || w.kind == MB_I16x16) {
        int delta = 0;
        if (cabac_.decision(ctx_[60 + (last_qp_delta_ != 0 ? 1 : 0)])) {
            int k = 1;
            int ctx = 62;
            while (cabac_.decision(ctx_[ctx])) {
                ctx = 63;
                if (++k > 104) {
                    return ERROR_INVALIDDATA;
                }
            }
            delta = (k & 1) ? (k + 1) / 2 : -(k / 2);
        }
        if (delta < -26 || delta > 25) {
            return ERROR_INVALIDDATA;
        }
        last_qp_delta_ = delta;
        qp_ = (qp_ + delta + 52) % 52;
        const int r = cabac_residual(w);
        if (r < 0) {
            return r;
        }
    } else {
        last_qp_delta_ = 0;
    }
    return 0;
}

void Decoder::neighbour_motion(int list, int nbx, int nby, int cur_z, bool &avail, int &ref, Mv &mv) const {
    if (nbx >= 0 && nbx < 4 && nby >= 0 && nby < 4) {
        avail = z_table_[nby][nbx] < cur_z;
    } else {
        const int dx = nbx < 0 ? -1 : (nbx > 3 ? 1 : 0);
        const int dy = nby < 0 ? -1 : 0;
        avail = (dy == 0 && dx == 1) ? false : mb_available(work_x_ + dx, work_y_ + dy);
    }
    if (!avail) {
        ref = -1;
        mv = Mv{};
        return;
    }
    const std::size_t g = static_cast<std::size_t>((work_y_ * 4 + nby) * w4_ + work_x_ * 4 + nbx);
    ref = cur_->ref_idx[list][g];
    mv = cur_->mv[list][g];
}

Mv Decoder::predict_mv(int list, int ref, int bx, int by, int bw, int hint) {
    const int cur_z = z_table_[by][bx];
    bool aa;
    bool ab;
    bool ac;
    int ra;
    int rb;
    int rc;
    Mv ma;
    Mv mb;
    Mv mc;
    neighbour_motion(list, bx - 1, by, cur_z, aa, ra, ma);
    neighbour_motion(list, bx, by - 1, cur_z, ab, rb, mb);
    neighbour_motion(list, bx + bw, by - 1, cur_z, ac, rc, mc);
    if (!ac) {
        neighbour_motion(list, bx - 1, by - 1, cur_z, ac, rc, mc);
    }
    if (hint == 1 && rb == ref) {
        return mb;
    }
    if (hint == 2 && ra == ref) {
        return ma;
    }
    if (hint == 3 && ra == ref) {
        return ma;
    }
    if (hint == 4 && rc == ref) {
        return mc;
    }
    if (!ab && !ac && aa) {
        mb = ma;
        mc = ma;
        rb = ra;
        rc = ra;
    }
    const int matches = (ra == ref) + (rb == ref) + (rc == ref);
    if (matches == 1) {
        if (ra == ref) {
            return ma;
        }
        if (rb == ref) {
            return mb;
        }
        return mc;
    }
    Mv out;
    out.x = static_cast<std::int16_t>(median3(ma.x, mb.x, mc.x));
    out.y = static_cast<std::int16_t>(median3(ma.y, mb.y, mc.y));
    return out;
}

void Decoder::set_motion(int list, int bx, int by, int bw, int bh, int ref, Mv mv) {
    const std::int32_t uid = ref >= 0 ? ref_list_[list][ref]->uid : -1;
    for (int y = by; y < by + bh; ++y) {
        const std::size_t g = static_cast<std::size_t>((work_y_ * 4 + y) * w4_ + work_x_ * 4 + bx);
        for (int x = 0; x < bw; ++x) {
            cur_->ref_idx[list][g + x] = static_cast<std::int8_t>(ref);
            cur_->mv[list][g + x] = mv;
            cur_->ref_uid[list][g + x] = uid;
        }
    }
}

void Decoder::derive_pskip() {
    bool aa;
    bool ab;
    int ra;
    int rb;
    Mv ma;
    Mv mb;
    neighbour_motion(0, -1, 0, 0, aa, ra, ma);
    neighbour_motion(0, 0, -1, 0, ab, rb, mb);
    Mv mv;
    if (!aa || !ab || (ra == 0 && ma.x == 0 && ma.y == 0) || (rb == 0 && mb.x == 0 && mb.y == 0)) {
        mv = Mv{};
    } else {
        mv = predict_mv(0, 0, 0, 0, 4, 0);
    }
    set_motion(0, 0, 0, 4, 4, 0, mv);
    set_motion(1, 0, 0, 4, 4, -1, Mv{});
}

void Decoder::derive_direct(MbWork &w, int mask) {
    if (sh_.direct_spatial) {
        derive_direct_spatial(w, mask);
    } else {
        derive_direct_temporal(w, mask);
    }
}

void Decoder::derive_direct_spatial(MbWork &w, int mask) {
    int ref[2];
    Mv mvp[2];
    for (int list = 0; list < 2; ++list) {
        bool av;
        int ra;
        int rb;
        int rc;
        Mv m;
        neighbour_motion(list, -1, 0, 0, av, ra, m);
        neighbour_motion(list, 0, -1, 0, av, rb, m);
        neighbour_motion(list, 4, -1, 0, av, rc, m);
        if (!av) {
            neighbour_motion(list, -1, -1, 0, av, rc, m);
        }
        ref[list] = min_positive(ra, min_positive(rb, rc));
    }
    bool direct_zero = false;
    if (ref[0] < 0 && ref[1] < 0) {
        ref[0] = ref[1] = 0;
        direct_zero = true;
    }
    for (int list = 0; list < 2; ++list) {
        mvp[list] = (!direct_zero && ref[list] >= 0) ? predict_mv(list, ref[list], 0, 0, 4, 0) : Mv{};
    }
    const Picture *col = ref_list_[1][0];
    const bool inference = sps_active_.direct_8x8_inference;
    for (int b8 = 0; b8 < 4; ++b8) {
        if (!((mask >> b8) & 1)) {
            continue;
        }
        const int ox = (b8 & 1) * 2;
        const int oy = (b8 >> 1) * 2;
        for (int s = 0; s < 4; ++s) {
            const int bx = ox + (s & 1);
            const int by = oy + (s >> 1);
            const int cx = inference ? (b8 & 1) * 3 : bx;
            const int cy = inference ? (b8 >> 1) * 3 : by;
            const std::size_t gc = static_cast<std::size_t>((w.y * 4 + cy) * w4_ + w.x * 4 + cx);
            bool col_zero = false;
            if (col_short_term_ && col->ref_idx[0].size() > gc) {
                int rcol;
                Mv mcol;
                if (col->ref_idx[0][gc] >= 0) {
                    rcol = col->ref_idx[0][gc];
                    mcol = col->mv[0][gc];
                } else {
                    rcol = col->ref_idx[1][gc];
                    mcol = col->mv[1][gc];
                }
                col_zero = rcol == 0 && mcol.x >= -1 && mcol.x <= 1 && mcol.y >= -1 && mcol.y <= 1;
            }
            for (int list = 0; list < 2; ++list) {
                if (ref[list] < 0) {
                    set_motion(list, bx, by, 1, 1, -1, Mv{});
                } else {
                    const Mv mv = (direct_zero || (ref[list] == 0 && col_zero)) ? Mv{} : mvp[list];
                    set_motion(list, bx, by, 1, 1, ref[list], mv);
                }
            }
        }
    }
}

void Decoder::derive_direct_temporal(MbWork &w, int mask) {
    const Picture *col = ref_list_[1][0];
    const bool inference = sps_active_.direct_8x8_inference;
    for (int b8 = 0; b8 < 4; ++b8) {
        if (!((mask >> b8) & 1)) {
            continue;
        }
        const int ox = (b8 & 1) * 2;
        const int oy = (b8 >> 1) * 2;
        for (int s = 0; s < 4; ++s) {
            const int bx = ox + (s & 1);
            const int by = oy + (s >> 1);
            const int cx = inference ? (b8 & 1) * 3 : bx;
            const int cy = inference ? (b8 >> 1) * 3 : by;
            const std::size_t gc = static_cast<std::size_t>((w.y * 4 + cy) * w4_ + w.x * 4 + cx);
            Mv mcol{};
            int ref0 = 0;
            if (col->ref_idx[0].size() > gc) {
                std::int32_t uid = -1;
                if (col->ref_idx[0][gc] >= 0) {
                    mcol = col->mv[0][gc];
                    uid = col->ref_uid[0][gc];
                } else if (col->ref_idx[1][gc] >= 0) {
                    mcol = col->mv[1][gc];
                    uid = col->ref_uid[1][gc];
                }
                if (uid >= 0) {
                    for (int i = 0; i < ref_count_[0]; ++i) {
                        if (ref_list_[0][i]->uid == uid) {
                            ref0 = i;
                            break;
                        }
                    }
                }
            }
            Mv mv0;
            Mv mv1;
            const int dsf = dist_scale_[ref0];
            if (dsf == 9999) {
                mv0 = mcol;
                mv1 = Mv{};
            } else {
                mv0.x = static_cast<std::int16_t>((dsf * mcol.x + 128) >> 8);
                mv0.y = static_cast<std::int16_t>((dsf * mcol.y + 128) >> 8);
                mv1.x = static_cast<std::int16_t>(mv0.x - mcol.x);
                mv1.y = static_cast<std::int16_t>(mv0.y - mcol.y);
            }
            set_motion(0, bx, by, 1, 1, ref0, mv0);
            set_motion(1, bx, by, 1, 1, 0, mv1);
        }
    }
}

void Decoder::derive_motion(MbWork &w) {
    if (w.kind == MB_PSKIP) {
        derive_pskip();
        return;
    }
    if (w.kind == MB_BSKIP || w.kind == MB_BDIRECT) {
        derive_direct(w, 0xf);
        return;
    }
    if (w.part == 3) {
        int mask = 0;
        for (int i = 0; i < 4; ++i) {
            if (w.sub_direct[i]) {
                mask |= 1 << i;
            }
        }
        if (mask) {
            derive_direct(w, mask);
        }
    }
    const int parts = w.part == 0 ? 1 : (w.part == 3 ? 4 : 2);
    for (int list = 0; list < 2; ++list) {
        for (int p = 0; p < parts; ++p) {
            if (w.part == 3 && w.sub_direct[p]) {
                continue;
            }
            if (!(w.pred[p] & (1 << list))) {
                const PartRect r = w.part == 3 ? sub_part_rect(p, 0, 0) : mb_part_rect(w.part, p);
                set_motion(list, r.x, r.y, r.w, r.h, -1, Mv{});
                continue;
            }
            const int ref = w.ref[list][w.part == 3 ? p : (w.part == 1 ? p * 2 : p)];
            const int count = w.part == 3 ? sub_part_count(w.sub_shape[p]) : 1;
            for (int j = 0; j < count; ++j) {
                const PartRect r = w.part == 3 ? sub_part_rect(p, w.sub_shape[p], j) : mb_part_rect(w.part, p);
                int hint = 0;
                if (w.part == 1) {
                    hint = p == 0 ? 1 : 2;
                } else if (w.part == 2) {
                    hint = p == 0 ? 3 : 4;
                }
                const Mv pred = predict_mv(list, ref, r.x, r.y, r.w, hint);
                const Mv d = w.mvd[list][z_table_[r.y][r.x]];
                Mv mv;
                mv.x = static_cast<std::int16_t>(pred.x + d.x);
                mv.y = static_cast<std::int16_t>(pred.y + d.y);
                set_motion(list, r.x, r.y, r.w, r.h, ref, mv);
            }
        }
    }
}

void Decoder::store_mb_info(const MbWork &w) {
    MbInfo &m = mb_info_[static_cast<std::size_t>(w.addr)];
    m.slice = slice_num_;
    m.kind = static_cast<std::uint8_t>(w.kind);
    m.intra = w.intra;
    m.skip = w.kind == MB_PSKIP || w.kind == MB_BSKIP;
    m.t8x8 = w.t8x8;
    m.chroma_mode = static_cast<std::uint8_t>(w.chroma_mode);
    m.cbp = static_cast<std::uint8_t>(w.kind == MB_IPCM ? 0x2f : w.cbp);
    m.cbf_dc = w.kind == MB_IPCM ? 7
                                 : static_cast<std::uint8_t>((w.luma_dc_coded ? 1 : 0) | (w.chroma_dc_coded[0] ? 2 : 0) |
                                                             (w.chroma_dc_coded[1] ? 4 : 0));
    int dm = 0;
    if (w.kind == MB_BSKIP || w.kind == MB_BDIRECT) {
        dm = 0xf;
    } else if (w.kind == MB_B && w.part == 3) {
        for (int i = 0; i < 4; ++i) {
            dm |= w.sub_direct[i] ? (1 << i) : 0;
        }
    }
    m.direct_mask = static_cast<std::uint8_t>(dm);
    const int qp = w.kind == MB_IPCM ? 0 : qp_;
    m.qp = qp;
    m.qpc[0] = chroma_qp_table[clip3(0, 51, qp + pps_.chroma_qp_offset[0])];
    m.qpc[1] = chroma_qp_table[clip3(0, 51, qp + pps_.chroma_qp_offset[1])];
    cur_->mb_intra[static_cast<std::size_t>(w.addr)] = w.intra ? 1 : 0;
    const int base = w.y * 4 * w4_ + w.x * 4;
    for (int by = 0; by < 4; ++by) {
        for (int bx = 0; bx < 4; ++bx) {
            const std::size_t g = static_cast<std::size_t>(base + by * w4_ + bx);
            const int blk = z_table_[by][bx];
            if (w.kind == MB_I4x4) {
                ipred_[g] = w.i4_modes[blk];
            } else if (w.kind == MB_I8x8) {
                ipred_[g] = w.i8_modes[blk >> 2];
            } else {
                ipred_[g] = 2;
            }
            if (w.kind == MB_IPCM) {
                nnz_[g] = 16;
            }
            if (w.t8x8) {
                const std::size_t g8 = static_cast<std::size_t>(base + (by & 2) * w4_ + (bx & 2));
                nz_deblock_[g] = (nnz_[g8] | nnz_[g8 + 1] | nnz_[g8 + w4_] | nnz_[g8 + w4_ + 1]) != 0 ? 1 : 0;
            } else {
                nz_deblock_[g] = nnz_[g] != 0 ? 1 : 0;
            }
        }
    }
    if (w.kind == MB_IPCM) {
        std::memset(&nnz_c_[0][static_cast<std::size_t>(w.addr) * 4], 16, 4);
        std::memset(&nnz_c_[1][static_cast<std::size_t>(w.addr) * 4], 16, 4);
    }
}

int Decoder::finish_mb_parse(MbWork &w) {
    if (w.kind == MB_I4x4 || w.kind == MB_I8x8) {
        const bool constrained = pps_.constrained_intra_pred;
        auto mode_of = [&](int nbx, int nby, bool &dc_forced) -> int {
            int mx = w.x;
            int my = w.y;
            int lx = nbx;
            int ly = nby;
            if (nbx < 0) {
                mx -= 1;
                lx = 3;
            }
            if (nby < 0) {
                my -= 1;
                ly = 3;
            }
            if (mx != w.x || my != w.y) {
                if (!mb_available(mx, my)) {
                    dc_forced = true;
                    return 2;
                }
                const auto &n = mb_info_[static_cast<std::size_t>(my * mb_width_ + mx)];
                if (!n.intra && constrained) {
                    dc_forced = true;
                    return 2;
                }
            }
            return ipred_[static_cast<std::size_t>((my * 4 + ly) * w4_ + mx * 4 + lx)];
        };
        if (w.kind == MB_I4x4) {
            for (int blk = 0; blk < 16; ++blk) {
                const int bx = block_x(blk);
                const int by = block_y(blk);
                bool forced = false;
                const int a = mode_of(bx - 1, by, forced);
                const int b = mode_of(bx, by - 1, forced);
                const int pred = forced ? 2 : std::min(a, b);
                const int rem = w.i4_modes[blk];
                const int mode = rem < 0 ? pred : (rem < pred ? rem : rem + 1);
                w.i4_modes[blk] = static_cast<std::int8_t>(mode);
                ipred_[static_cast<std::size_t>((w.y * 4 + by) * w4_ + w.x * 4 + bx)] = static_cast<std::int8_t>(mode);
            }
        } else {
            for (int b8 = 0; b8 < 4; ++b8) {
                const int bx = (b8 & 1) * 2;
                const int by = (b8 >> 1) * 2;
                bool forced = false;
                const int a = mode_of(bx - 1, by, forced);
                const int b = mode_of(bx, by - 1, forced);
                const int pred = forced ? 2 : std::min(a, b);
                const int rem = w.i8_modes[b8];
                const int mode = rem < 0 ? pred : (rem < pred ? rem : rem + 1);
                w.i8_modes[b8] = static_cast<std::int8_t>(mode);
                for (int s = 0; s < 4; ++s) {
                    ipred_[static_cast<std::size_t>((w.y * 4 + by + (s >> 1)) * w4_ + w.x * 4 + bx + (s & 1))] =
                        static_cast<std::int8_t>(mode);
                }
            }
        }
    }
    if (w.intra) {
        for (int l = 0; l < 2; ++l) {
            set_motion(l, 0, 0, 4, 4, -1, Mv{});
        }
    } else {
        derive_motion(w);
    }
    store_mb_info(w);
    reconstruct(w);
    ++pic_mbs_decoded_;
    return 0;
}

}
