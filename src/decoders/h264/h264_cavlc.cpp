#include "decoders/h264/h264_dec.hpp"

#include "libnxutil/error.hpp"

#include <algorithm>
#include <cstring>

namespace nx::h264 {

namespace {

struct VlcEntry {
    std::uint16_t code;
    std::uint8_t len;
    std::uint8_t value;
};

struct Vlc {
    std::vector<VlcEntry> entries;

    void add(int code, int len, int value) {
        if (len > 0) {
            entries.push_back(VlcEntry{static_cast<std::uint16_t>(code), static_cast<std::uint8_t>(len),
                                       static_cast<std::uint8_t>(value)});
        }
    }

    void finish() {
        std::stable_sort(entries.begin(), entries.end(), [](const VlcEntry &a, const VlcEntry &b) { return a.len < b.len; });
    }

    int decode(BitReader &br) const {
        const std::uint32_t bits = br.peek(16);
        for (const VlcEntry &e : entries) {
            if ((bits >> (16 - e.len)) == e.code) {
                br.skip(e.len);
                return e.value;
            }
        }
        return -1;
    }
};

struct VlcSet {
    Vlc coeff_token[5];
    Vlc total_zeros[15];
    Vlc chroma_total_zeros[3];
    Vlc run_before[7];

    VlcSet() {
        for (int t = 0; t < 4; ++t) {
            for (int i = 0; i < 68; ++i) {
                coeff_token[t].add(coeff_token_code[t][i], coeff_token_len[t][i], i);
            }
            coeff_token[t].finish();
        }
        for (int i = 0; i < 20; ++i) {
            coeff_token[4].add(chroma_dc_coeff_token_code[i], chroma_dc_coeff_token_len[i], i);
        }
        coeff_token[4].finish();
        for (int t = 0; t < 15; ++t) {
            for (int i = 0; i < 16; ++i) {
                total_zeros[t].add(total_zeros_code[t][i], total_zeros_len[t][i], i);
            }
            total_zeros[t].finish();
        }
        for (int t = 0; t < 3; ++t) {
            for (int i = 0; i < 4; ++i) {
                chroma_total_zeros[t].add(chroma_dc_total_zeros_code[t][i], chroma_dc_total_zeros_len[t][i], i);
            }
            chroma_total_zeros[t].finish();
        }
        for (int t = 0; t < 7; ++t) {
            for (int i = 0; i < 16; ++i) {
                run_before[t].add(run_before_code[t][i], run_before_len[t][i], i);
            }
            run_before[t].finish();
        }
    }
};

const VlcSet &vlcs() {
    static const VlcSet set;
    return set;
}

constexpr int P_SHAPE[5] = {0, 1, 2, 3, 3};
constexpr int B_MB_SHAPE[23] = {0, 0, 0, 0, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 3};
constexpr int B_MB_PRED[23][2] = {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {1, 1}, {1, 1}, {2, 2}, {2, 2},
                                  {1, 2}, {1, 2}, {2, 1}, {2, 1}, {1, 3}, {1, 3}, {2, 3}, {2, 3},
                                  {3, 1}, {3, 1}, {3, 2}, {3, 2}, {3, 3}, {3, 3}, {0, 0}};
constexpr int B_SUB_SHAPE[13] = {0, 0, 0, 0, 1, 2, 1, 2, 1, 2, 3, 3, 3};
constexpr int B_SUB_PRED[13] = {0, 1, 2, 3, 1, 1, 2, 2, 3, 3, 1, 2, 3};

struct Rect {
    int x;
    int y;
    int w;
    int h;
};

Rect part_rect(int shape, int idx) {
    switch (shape) {
    case 1:
        return {0, idx * 2, 4, 2};
    case 2:
        return {idx * 2, 0, 2, 4};
    default:
        return {0, 0, 4, 4};
    }
}

Rect sub_rect(int b8, int sub_shape, int idx) {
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

int sub_count(int sub_shape) { return sub_shape == 0 ? 1 : (sub_shape == 3 ? 4 : 2); }

int read_te(BitReader &br, int max) {
    if (max == 1) {
        return br.read(1) ? 0 : 1;
    }
    const std::uint32_t v = br.ue();
    return v > 255 ? 255 : static_cast<int>(v);
}

}

int Decoder::cavlc_block(BitReader &br, int nc, int max_coeff, std::int32_t *levels, int &total) {
    const VlcSet &v = vlcs();
    const int table = nc < 0 ? 4 : (nc < 2 ? 0 : (nc < 4 ? 1 : (nc < 8 ? 2 : 3)));
    const int token = v.coeff_token[table].decode(br);
    if (token < 0) {
        return -1;
    }
    const int t1 = token & 3;
    const int tc = token >> 2;
    total = tc;
    std::memset(levels, 0, sizeof(std::int32_t) * static_cast<std::size_t>(max_coeff));
    if (tc == 0) {
        return 0;
    }
    if (tc > max_coeff || t1 > tc) {
        return -1;
    }
    int level[16];
    int suffix_len = (tc > 10 && t1 < 3) ? 1 : 0;
    for (int i = 0; i < tc; ++i) {
        if (i < t1) {
            level[i] = br.read(1) ? -1 : 1;
            continue;
        }
        int prefix = 0;
        while (br.read(1) == 0) {
            if (++prefix > 31 || br.overrun()) {
                return -1;
            }
        }
        int code = std::min(15, prefix) << suffix_len;
        int size;
        if (prefix == 14 && suffix_len == 0) {
            size = 4;
        } else if (prefix >= 15) {
            size = prefix - 3;
        } else {
            size = suffix_len;
        }
        if (size > 0) {
            if (size > 28) {
                return -1;
            }
            code += static_cast<int>(br.read(size));
        }
        if (prefix >= 15 && suffix_len == 0) {
            code += 15;
        }
        if (prefix >= 16) {
            code += (1 << (prefix - 3)) - 4096;
        }
        if (i == t1 && t1 < 3) {
            code += 2;
        }
        level[i] = (code % 2 == 0) ? (code + 2) >> 1 : (-code - 1) >> 1;
        if (suffix_len == 0) {
            suffix_len = 1;
        }
        if (std::abs(level[i]) > (3 << (suffix_len - 1)) && suffix_len < 6) {
            ++suffix_len;
        }
    }
    int zeros = 0;
    if (tc < max_coeff) {
        zeros = nc < 0 ? v.chroma_total_zeros[tc - 1].decode(br) : v.total_zeros[tc - 1].decode(br);
        if (zeros < 0 || zeros + tc > max_coeff) {
            return -1;
        }
    }
    int run[16];
    int left = zeros;
    for (int i = 0; i < tc - 1; ++i) {
        if (left > 0) {
            run[i] = v.run_before[std::min(left, 7) - 1].decode(br);
            if (run[i] < 0 || run[i] > left) {
                return -1;
            }
            left -= run[i];
        } else {
            run[i] = 0;
        }
    }
    run[tc - 1] = left;
    int pos = -1;
    for (int i = tc - 1; i >= 0; --i) {
        pos += run[i] + 1;
        if (pos >= max_coeff) {
            return -1;
        }
        levels[pos] = std::clamp(level[i], -65536, 65535);
    }
    return 0;
}

int Decoder::cavlc_nc_luma(int bx, int by, const MbWork &w) {
    auto get = [&](int nbx, int nby, bool &avail) -> int {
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
        if ((mx != w.x || my != w.y) && !mb_available(mx, my)) {
            avail = false;
            return 0;
        }
        avail = true;
        return nnz_[static_cast<std::size_t>((my * 4 + ly) * w4_ + mx * 4 + lx)];
    };
    bool aa;
    bool ab;
    const int na = get(bx - 1, by, aa);
    const int nb = get(bx, by - 1, ab);
    if (aa && ab) {
        return (na + nb + 1) >> 1;
    }
    return aa ? na : (ab ? nb : 0);
}

int Decoder::cavlc_nc_chroma(int plane, int cx, int cy) {
    const MbWork &w = work_;
    auto get = [&](int nx, int ny, bool &avail) -> int {
        int mx = w.x;
        int my = w.y;
        int lx = nx;
        int ly = ny;
        if (nx < 0) {
            mx -= 1;
            lx = 1;
        }
        if (ny < 0) {
            my -= 1;
            ly = 1;
        }
        if ((mx != w.x || my != w.y) && !mb_available(mx, my)) {
            avail = false;
            return 0;
        }
        avail = true;
        return nnz_c_[plane][static_cast<std::size_t>((my * mb_width_ + mx) * 4 + ly * 2 + lx)];
    };
    bool aa;
    bool ab;
    const int na = get(cx - 1, cy, aa);
    const int nb = get(cx, cy - 1, ab);
    if (aa && ab) {
        return (na + nb + 1) >> 1;
    }
    return aa ? na : (ab ? nb : 0);
}

int Decoder::cavlc_residual(MbWork &w, BitReader &br) {
    std::int32_t levels[64];
    const bool intra = w.intra;
    const int list_y = intra ? 0 : 3;
    const int qp = qp_;
    int total = 0;
    if (w.kind == MB_I16x16) {
        if (cavlc_block(br, cavlc_nc_luma(0, 0, w), 16, levels, total) < 0) {
            return ERROR_INVALIDDATA;
        }
        if (total > 0) {
            w.luma_dc_coded = true;
            luma_dc_transform(w, levels, qp, list_y);
        }
        for (int blk = 0; blk < 16; ++blk) {
            const int bx = block_x(blk);
            const int by = block_y(blk);
            if (!(w.cbp & 15)) {
                continue;
            }
            if (cavlc_block(br, cavlc_nc_luma(bx, by, w), 15, levels, total) < 0) {
                return ERROR_INVALIDDATA;
            }
            nnz_[static_cast<std::size_t>((w.y * 4 + by) * w4_ + w.x * 4 + bx)] = static_cast<std::uint8_t>(total);
            if (total > 0) {
                const std::int32_t dc = (w.luma_coded >> blk) & 1 ? w.coef[blk][0] : 0;
                dequant_block4(w.coef[blk], levels, 1, 15, list_y, qp);
                w.coef[blk][0] = dc;
                w.luma_coded |= 1u << blk;
            }
        }
    } else {
        for (int b8 = 0; b8 < 4; ++b8) {
            if (!((w.cbp >> b8) & 1)) {
                continue;
            }
            if (w.t8x8) {
                std::int32_t combined[64];
                std::memset(combined, 0, sizeof(combined));
                bool any = false;
                for (int s = 0; s < 4; ++s) {
                    const int blk = b8 * 4 + s;
                    const int bx = block_x(blk);
                    const int by = block_y(blk);
                    if (cavlc_block(br, cavlc_nc_luma(bx, by, w), 16, levels, total) < 0) {
                        return ERROR_INVALIDDATA;
                    }
                    nnz_[static_cast<std::size_t>((w.y * 4 + by) * w4_ + w.x * 4 + bx)] = static_cast<std::uint8_t>(total);
                    for (int k = 0; k < 16; ++k) {
                        combined[4 * k + s] = levels[k];
                    }
                    any = any || total > 0;
                }
                if (any) {
                    dequant_block8(w.coef8[b8], combined, intra ? 0 : 1, qp);
                    w.luma_coded |= 0xfu << (b8 * 4);
                }
            } else {
                for (int s = 0; s < 4; ++s) {
                    const int blk = b8 * 4 + s;
                    const int bx = block_x(blk);
                    const int by = block_y(blk);
                    if (cavlc_block(br, cavlc_nc_luma(bx, by, w), 16, levels, total) < 0) {
                        return ERROR_INVALIDDATA;
                    }
                    nnz_[static_cast<std::size_t>((w.y * 4 + by) * w4_ + w.x * 4 + bx)] = static_cast<std::uint8_t>(total);
                    if (total > 0) {
                        dequant_block4(w.coef[blk], levels, 0, 16, list_y, qp);
                        w.luma_coded |= 1u << blk;
                    }
                }
            }
        }
    }
    const int cbp_c = w.cbp >> 4;
    if (cbp_c != 0) {
        for (int p = 0; p < 2; ++p) {
            const int qpc = chroma_qp_table[clip3(0, 51, qp + pps_.chroma_qp_offset[p])];
            if (cavlc_block(br, -1, 4, levels, total) < 0) {
                return ERROR_INVALIDDATA;
            }
            if (total > 0) {
                w.chroma_dc_coded[p] = true;
                chroma_dc_transform(w, p, levels, qpc, (intra ? 0 : 3) + 1 + p);
            }
        }
    }
    if (cbp_c == 2) {
        for (int p = 0; p < 2; ++p) {
            const int qpc = chroma_qp_table[clip3(0, 51, qp + pps_.chroma_qp_offset[p])];
            for (int b = 0; b < 4; ++b) {
                if (cavlc_block(br, cavlc_nc_chroma(p, b & 1, b >> 1), 15, levels, total) < 0) {
                    return ERROR_INVALIDDATA;
                }
                nnz_c_[p][static_cast<std::size_t>(w.addr * 4 + b)] = static_cast<std::uint8_t>(total);
                if (total > 0) {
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

int Decoder::cavlc_mb(MbWork &w, BitReader &br) {
    const std::uint32_t raw = br.ue();
    const int st = sh_.slice_type;
    int itype = -1;
    int type = static_cast<int>(raw);
    if (st == SLICE_I) {
        itype = type;
    } else if (st == SLICE_P) {
        if (type >= 5) {
            itype = type - 5;
        }
    } else if (type >= 23) {
        itype = type - 23;
    }
    if (itype > 25 || raw > 48) {
        return ERROR_INVALIDDATA;
    }
    w.mb_type = type;
    if (itype >= 0) {
        w.intra = true;
        if (itype == 25) {
            w.kind = MB_IPCM;
            br.align();
            if (br.bits_left() < 384 * 8) {
                return ERROR_INVALIDDATA;
            }
            for (int i = 0; i < 384; ++i) {
                w.pcm[i] = static_cast<std::uint8_t>(br.read(8));
            }
            return 0;
        }
        if (itype == 0) {
            w.kind = MB_I4x4;
            if (pps_.transform_8x8_mode) {
                w.t8x8 = br.flag();
            }
            const int count = w.t8x8 ? 4 : 16;
            for (int i = 0; i < count; ++i) {
                int mode = -1;
                if (!br.flag()) {
                    mode = static_cast<int>(br.read(3));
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
            w.i16_mode = (itype - 1) % 4;
            w.cbp = (((itype - 1) / 4) % 3) << 4 | (itype >= 13 ? 15 : 0);
        }
        const std::uint32_t cm = br.ue();
        if (cm > 3) {
            return ERROR_INVALIDDATA;
        }
        w.chroma_mode = static_cast<int>(cm);
    } else if (st == SLICE_P) {
        w.kind = MB_P;
        w.part = P_SHAPE[type];
        const bool ref0 = type == 4;
        if (w.part != 3) {
            const int parts = w.part == 0 ? 1 : 2;
            for (int p = 0; p < parts; ++p) {
                w.pred[p] = PRED_L0;
            }
            for (int p = 0; p < parts; ++p) {
                int ref = 0;
                if (sh_.num_ref_idx[0] > 1) {
                    ref = read_te(br, sh_.num_ref_idx[0] - 1);
                }
                if (ref >= ref_count_[0]) {
                    return ERROR_INVALIDDATA;
                }
                const Rect r = part_rect(w.part, p);
                for (int q = 0; q < 4; ++q) {
                    const int qx = (q & 1) * 2;
                    const int qy = (q >> 1) * 2;
                    if (qx >= r.x && qx < r.x + r.w && qy >= r.y && qy < r.y + r.h) {
                        w.ref[0][q] = ref;
                    }
                }
            }
            for (int p = 0; p < parts; ++p) {
                const Rect r = part_rect(w.part, p);
                Mv mvd;
                const int dx = br.se();
                const int dy = br.se();
                if (dx < -32768 || dx > 32767 || dy < -32768 || dy > 32767) {
                    return ERROR_INVALIDDATA;
                }
                mvd.x = static_cast<std::int16_t>(dx);
                mvd.y = static_cast<std::int16_t>(dy);
                w.mvd[0][z_index(r.x, r.y)] = mvd;
            }
        } else {
            for (int i = 0; i < 4; ++i) {
                const std::uint32_t sub = br.ue();
                if (sub > 3) {
                    return ERROR_INVALIDDATA;
                }
                w.sub_type[i] = static_cast<int>(sub);
                w.sub_shape[i] = static_cast<int>(sub);
                w.pred[i] = PRED_L0;
            }
            for (int i = 0; i < 4; ++i) {
                int ref = 0;
                if (sh_.num_ref_idx[0] > 1 && !ref0) {
                    ref = read_te(br, sh_.num_ref_idx[0] - 1);
                }
                if (ref >= ref_count_[0]) {
                    return ERROR_INVALIDDATA;
                }
                w.ref[0][i] = ref;
            }
            for (int i = 0; i < 4; ++i) {
                for (int j = 0; j < sub_count(w.sub_shape[i]); ++j) {
                    const Rect r = sub_rect(i, w.sub_shape[i], j);
                    const int dx = br.se();
                    const int dy = br.se();
                    if (dx < -32768 || dx > 32767 || dy < -32768 || dy > 32767) {
                        return ERROR_INVALIDDATA;
                    }
                    w.mvd[0][z_index(r.x, r.y)] = Mv{static_cast<std::int16_t>(dx), static_cast<std::int16_t>(dy)};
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
            int parts;
            if (w.part != 3) {
                parts = w.part == 0 ? 1 : 2;
                for (int p = 0; p < parts; ++p) {
                    w.pred[p] = B_MB_PRED[type][p];
                }
            } else {
                parts = 4;
                for (int i = 0; i < 4; ++i) {
                    const std::uint32_t sub = br.ue();
                    if (sub > 12) {
                        return ERROR_INVALIDDATA;
                    }
                    w.sub_type[i] = static_cast<int>(sub);
                    w.sub_shape[i] = B_SUB_SHAPE[sub];
                    w.pred[i] = B_SUB_PRED[sub];
                    w.sub_direct[i] = sub == 0;
                }
            }
            for (int list = 0; list < 2; ++list) {
                for (int p = 0; p < parts; ++p) {
                    if (!(w.pred[p] & (1 << list))) {
                        continue;
                    }
                    int ref = 0;
                    if (sh_.num_ref_idx[list] > 1) {
                        ref = read_te(br, sh_.num_ref_idx[list] - 1);
                    }
                    if (ref >= ref_count_[list]) {
                        return ERROR_INVALIDDATA;
                    }
                    const Rect r = w.part == 3 ? sub_rect(p, 0, 0) : part_rect(w.part, p);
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
                    const int count = w.part == 3 ? sub_count(w.sub_shape[p]) : 1;
                    for (int j = 0; j < count; ++j) {
                        const Rect r = w.part == 3 ? sub_rect(p, w.sub_shape[p], j) : part_rect(w.part, p);
                        const int dx = br.se();
                        const int dy = br.se();
                        if (dx < -32768 || dx > 32767 || dy < -32768 || dy > 32767) {
                            return ERROR_INVALIDDATA;
                        }
                        w.mvd[list][z_index(r.x, r.y)] = Mv{static_cast<std::int16_t>(dx), static_cast<std::int16_t>(dy)};
                    }
                }
            }
        }
    }
    if (w.kind != MB_I16x16) {
        const std::uint32_t code = br.ue();
        if (code > 47) {
            return ERROR_INVALIDDATA;
        }
        w.cbp = w.intra ? me_intra_cbp[code] : me_inter_cbp[code];
        if ((w.cbp & 15) && pps_.transform_8x8_mode && !w.intra) {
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
                w.t8x8 = br.flag();
            }
        }
    }
    if (w.cbp != 0 || w.kind == MB_I16x16) {
        const int delta = br.se();
        if (delta < -26 || delta > 25) {
            return ERROR_INVALIDDATA;
        }
        qp_ = (qp_ + delta + 52) % 52;
        const int r = cavlc_residual(w, br);
        if (r < 0) {
            return r;
        }
    }
    if (br.overrun()) {
        return ERROR_INVALIDDATA;
    }
    return 0;
}

int Decoder::decode_slice_cavlc(BitReader &br) {
    {
        const std::uint8_t *d = br.data();
        std::size_t n = br.size_bits() / 8;
        while (n > 0 && d[n - 1] == 0) {
            --n;
        }
        if (n == 0) {
            return ERROR_INVALIDDATA;
        }
        int tz = 0;
        while (tz < 8 && !((d[n - 1] >> tz) & 1)) {
            ++tz;
        }
        rbsp_last_bit_ = (n - 1) * 8 + static_cast<std::size_t>(7 - tz);
    }
    MbWork &w = work_;
    int addr = sh_.first_mb;
    while (true) {
        if (sh_.slice_type != SLICE_I) {
            const std::uint32_t run = br.ue();
            if (br.overrun() || run > static_cast<std::uint32_t>(mb_count_ - addr)) {
                return ERROR_INVALIDDATA;
            }
            for (std::uint32_t i = 0; i < run; ++i) {
                if (mb_info_[static_cast<std::size_t>(addr)].slice >= 0) {
                    return ERROR_INVALIDDATA;
                }
                begin_mb(w, addr);
                work_x_ = w.x;
                work_y_ = w.y;
                w.kind = sh_.slice_type == SLICE_B ? MB_BSKIP : MB_PSKIP;
                finish_mb_parse(w);
                ++addr;
            }
            if (run > 0 && br.pos() >= rbsp_last_bit_) {
                return 0;
            }
        }
        if (addr >= mb_count_ || mb_info_[static_cast<std::size_t>(addr)].slice >= 0) {
            return ERROR_INVALIDDATA;
        }
        begin_mb(w, addr);
        work_x_ = w.x;
        work_y_ = w.y;
        int r = cavlc_mb(w, br);
        if (r < 0) {
            return r;
        }
        r = finish_mb_parse(w);
        if (r < 0) {
            return r;
        }
        ++addr;
        if (br.pos() >= rbsp_last_bit_) {
            return 0;
        }
    }
}

}
