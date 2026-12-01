#include "decoders/h264/h264_dec.hpp"

#include <cstdlib>

namespace nx::h264 {

namespace {

inline bool mv_far(Mv a, Mv b) { return std::abs(a.x - b.x) >= 4 || std::abs(a.y - b.y) >= 4; }

void filter_luma(std::uint8_t *pix, int across, int along, const int bs[4], int qp, int alpha_off, int beta_off) {
    const int ia = clip3(0, 51, qp + alpha_off);
    const int ib = clip3(0, 51, qp + beta_off);
    const int alpha = deblock_alpha[ia];
    const int beta = deblock_beta[ib];
    if (alpha == 0 || beta == 0) {
        return;
    }
    for (int i = 0; i < 16; ++i) {
        const int s = bs[i >> 2];
        if (s == 0) {
            continue;
        }
        std::uint8_t *p = pix + i * along;
        const int p0 = p[-across];
        const int p1 = p[-2 * across];
        const int q0 = p[0];
        const int q1 = p[across];
        if (std::abs(p0 - q0) >= alpha || std::abs(p1 - p0) >= beta || std::abs(q1 - q0) >= beta) {
            continue;
        }
        const int p2 = p[-3 * across];
        const int q2 = p[2 * across];
        const int ap = std::abs(p2 - p0);
        const int aq = std::abs(q2 - q0);
        if (s < 4) {
            const int tc0 = deblock_tc0[ia][s - 1];
            const int tc = tc0 + (ap < beta ? 1 : 0) + (aq < beta ? 1 : 0);
            const int delta = clip3(-tc, tc, (((q0 - p0) << 2) + (p1 - q1) + 4) >> 3);
            p[-across] = clip_pixel(p0 + delta);
            p[0] = clip_pixel(q0 - delta);
            if (ap < beta) {
                p[-2 * across] = static_cast<std::uint8_t>(p1 + clip3(-tc0, tc0, (p2 + ((p0 + q0 + 1) >> 1) - (p1 << 1)) >> 1));
            }
            if (aq < beta) {
                p[across] = static_cast<std::uint8_t>(q1 + clip3(-tc0, tc0, (q2 + ((p0 + q0 + 1) >> 1) - (q1 << 1)) >> 1));
            }
        } else {
            const int p3 = p[-4 * across];
            const int q3 = p[3 * across];
            const bool strong = std::abs(p0 - q0) < ((alpha >> 2) + 2);
            if (ap < beta && strong) {
                p[-across] = static_cast<std::uint8_t>((p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3);
                p[-2 * across] = static_cast<std::uint8_t>((p2 + p1 + p0 + q0 + 2) >> 2);
                p[-3 * across] = static_cast<std::uint8_t>((2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3);
            } else {
                p[-across] = static_cast<std::uint8_t>((2 * p1 + p0 + q1 + 2) >> 2);
            }
            if (aq < beta && strong) {
                p[0] = static_cast<std::uint8_t>((p1 + 2 * p0 + 2 * q0 + 2 * q1 + q2 + 4) >> 3);
                p[across] = static_cast<std::uint8_t>((p0 + q0 + q1 + q2 + 2) >> 2);
                p[2 * across] = static_cast<std::uint8_t>((2 * q3 + 3 * q2 + q1 + q0 + p0 + 4) >> 3);
            } else {
                p[0] = static_cast<std::uint8_t>((2 * q1 + q0 + p1 + 2) >> 2);
            }
        }
    }
}

void filter_chroma(std::uint8_t *pix, int across, int along, const int bs[4], int qp, int alpha_off, int beta_off) {
    const int ia = clip3(0, 51, qp + alpha_off);
    const int ib = clip3(0, 51, qp + beta_off);
    const int alpha = deblock_alpha[ia];
    const int beta = deblock_beta[ib];
    if (alpha == 0 || beta == 0) {
        return;
    }
    for (int i = 0; i < 8; ++i) {
        const int s = bs[i >> 1];
        if (s == 0) {
            continue;
        }
        std::uint8_t *p = pix + i * along;
        const int p0 = p[-across];
        const int p1 = p[-2 * across];
        const int q0 = p[0];
        const int q1 = p[across];
        if (std::abs(p0 - q0) >= alpha || std::abs(p1 - p0) >= beta || std::abs(q1 - q0) >= beta) {
            continue;
        }
        if (s < 4) {
            const int tc = deblock_tc0[ia][s - 1] + 1;
            const int delta = clip3(-tc, tc, (((q0 - p0) << 2) + (p1 - q1) + 4) >> 3);
            p[-across] = clip_pixel(p0 + delta);
            p[0] = clip_pixel(q0 - delta);
        } else {
            p[-across] = static_cast<std::uint8_t>((2 * p1 + p0 + q1 + 2) >> 2);
            p[0] = static_cast<std::uint8_t>((2 * q1 + q0 + p1 + 2) >> 2);
        }
    }
}

}

void Decoder::deblock_picture() {
    for (int my = 0; my < mb_height_; ++my) {
        for (int mx = 0; mx < mb_width_; ++mx) {
            if (mb_info_[static_cast<std::size_t>(my * mb_width_ + mx)].slice >= 0) {
                deblock_mb(mx, my);
            }
        }
    }
}

void Decoder::deblock_mb(int mx, int my) {
    const int addr = my * mb_width_ + mx;
    const MbInfo &q = mb_info_[static_cast<std::size_t>(addr)];
    const SliceDeblock &sd = slice_deblock_[static_cast<std::size_t>(q.slice)];
    if (sd.disable == 1) {
        return;
    }
    const bool left_ok = mx > 0 && mb_info_[static_cast<std::size_t>(addr - 1)].slice >= 0 &&
                         (sd.disable != 2 || mb_info_[static_cast<std::size_t>(addr - 1)].slice == q.slice);
    const bool top_ok = my > 0 && mb_info_[static_cast<std::size_t>(addr - mb_width_)].slice >= 0 &&
                        (sd.disable != 2 || mb_info_[static_cast<std::size_t>(addr - mb_width_)].slice == q.slice);
    const Picture &pic = *cur_;
    auto motion_bs = [&](std::size_t gp, std::size_t gq) -> int {
        const int pr0 = pic.ref_uid[0][gp];
        const int pr1 = pic.ref_uid[1][gp];
        const int qr0 = pic.ref_uid[0][gq];
        const int qr1 = pic.ref_uid[1][gq];
        const int pc = (pr0 >= 0) + (pr1 >= 0);
        const int qc = (qr0 >= 0) + (qr1 >= 0);
        if (pc != qc) {
            return 1;
        }
        if (pc == 1) {
            const int pr = pr0 >= 0 ? pr0 : pr1;
            const int qr = qr0 >= 0 ? qr0 : qr1;
            if (pr != qr) {
                return 1;
            }
            const Mv pm = pr0 >= 0 ? pic.mv[0][gp] : pic.mv[1][gp];
            const Mv qm = qr0 >= 0 ? pic.mv[0][gq] : pic.mv[1][gq];
            return mv_far(pm, qm) ? 1 : 0;
        }
        if (pc == 0) {
            return 0;
        }
        if (!((pr0 == qr0 && pr1 == qr1) || (pr0 == qr1 && pr1 == qr0))) {
            return 1;
        }
        const Mv p0 = pic.mv[0][gp];
        const Mv p1 = pic.mv[1][gp];
        const Mv q0 = pic.mv[0][gq];
        const Mv q1 = pic.mv[1][gq];
        if (pr0 != pr1) {
            if (pr0 == qr0) {
                return (mv_far(p0, q0) || mv_far(p1, q1)) ? 1 : 0;
            }
            return (mv_far(p0, q1) || mv_far(p1, q0)) ? 1 : 0;
        }
        return ((mv_far(p0, q0) || mv_far(p1, q1)) && (mv_far(p0, q1) || mv_far(p1, q0))) ? 1 : 0;
    };
    int bs_v[4][4]{};
    int bs_h[4][4]{};
    const std::size_t base = static_cast<std::size_t>(my * 4 * w4_ + mx * 4);
    for (int dir = 0; dir < 2; ++dir) {
        for (int e = 0; e < 4; ++e) {
            int(&bs)[4] = dir == 0 ? bs_v[e] : bs_h[e];
            if (e == 0 && !(dir == 0 ? left_ok : top_ok)) {
                continue;
            }
            if (e != 0 && q.t8x8 && (e & 1)) {
                continue;
            }
            const MbInfo &p = e == 0 ? mb_info_[static_cast<std::size_t>(dir == 0 ? addr - 1 : addr - mb_width_)] : q;
            for (int k = 0; k < 4; ++k) {
                const int qbx = dir == 0 ? e : k;
                const int qby = dir == 0 ? k : e;
                const std::size_t gq = base + static_cast<std::size_t>(qby * w4_ + qbx);
                const std::size_t gp = dir == 0 ? gq - 1 : gq - static_cast<std::size_t>(w4_);
                int v;
                if (e == 0 && (p.intra || q.intra)) {
                    v = 4;
                } else if (q.intra) {
                    v = 3;
                } else if (nz_deblock_[gp] || nz_deblock_[gq]) {
                    v = 2;
                } else {
                    v = motion_bs(gp, gq);
                }
                bs[k] = v;
            }
        }
    }
    const int ys = cur_->stride[0];
    std::uint8_t *luma = cur_->plane[0].data() + static_cast<std::ptrdiff_t>(my * 16) * ys + mx * 16;
    for (int e = 0; e < 4; ++e) {
        if ((e == 0 && !left_ok) || (e != 0 && q.t8x8 && (e & 1))) {
            continue;
        }
        const int qp_p = e == 0 ? mb_info_[static_cast<std::size_t>(addr - 1)].qp : q.qp;
        filter_luma(luma + e * 4, 1, ys, bs_v[e], (qp_p + q.qp + 1) >> 1, sd.alpha, sd.beta);
    }
    for (int e = 0; e < 4; ++e) {
        if ((e == 0 && !top_ok) || (e != 0 && q.t8x8 && (e & 1))) {
            continue;
        }
        const int qp_p = e == 0 ? mb_info_[static_cast<std::size_t>(addr - mb_width_)].qp : q.qp;
        filter_luma(luma + e * 4 * ys, ys, 1, bs_h[e], (qp_p + q.qp + 1) >> 1, sd.alpha, sd.beta);
    }
    for (int c = 0; c < 2; ++c) {
        const int cs = cur_->stride[1 + c];
        std::uint8_t *chroma = cur_->plane[1 + c].data() + static_cast<std::ptrdiff_t>(my * 8) * cs + mx * 8;
        for (int e = 0; e < 4; e += 2) {
            if (e == 0 && !left_ok) {
                continue;
            }
            const int qp_p = e == 0 ? mb_info_[static_cast<std::size_t>(addr - 1)].qpc[c] : q.qpc[c];
            filter_chroma(chroma + (e / 2) * 4, 1, cs, bs_v[e], (qp_p + q.qpc[c] + 1) >> 1, sd.alpha, sd.beta);
        }
        for (int e = 0; e < 4; e += 2) {
            if (e == 0 && !top_ok) {
                continue;
            }
            const int qp_p = e == 0 ? mb_info_[static_cast<std::size_t>(addr - mb_width_)].qpc[c] : q.qpc[c];
            filter_chroma(chroma + (e / 2) * 4 * cs, cs, 1, bs_h[e], (qp_p + q.qpc[c] + 1) >> 1, sd.alpha, sd.beta);
        }
    }
}

}
