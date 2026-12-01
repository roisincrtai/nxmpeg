#include "decoders/h264/h264_dec.hpp"

#include <algorithm>
#include <cstring>

namespace nx::h264 {

namespace {

void idct4_add(std::uint8_t *dst, int stride, const std::int32_t *c) {
    int t[16];
    for (int i = 0; i < 4; ++i) {
        const int d0 = c[i * 4 + 0];
        const int d1 = c[i * 4 + 1];
        const int d2 = c[i * 4 + 2];
        const int d3 = c[i * 4 + 3];
        const int e = d0 + d2;
        const int f = d0 - d2;
        const int g = (d1 >> 1) - d3;
        const int h = d1 + (d3 >> 1);
        t[i * 4 + 0] = e + h;
        t[i * 4 + 1] = f + g;
        t[i * 4 + 2] = f - g;
        t[i * 4 + 3] = e - h;
    }
    for (int j = 0; j < 4; ++j) {
        const int d0 = t[0 * 4 + j];
        const int d1 = t[1 * 4 + j];
        const int d2 = t[2 * 4 + j];
        const int d3 = t[3 * 4 + j];
        const int e = d0 + d2;
        const int f = d0 - d2;
        const int g = (d1 >> 1) - d3;
        const int h = d1 + (d3 >> 1);
        const int r[4] = {e + h, f + g, f - g, e - h};
        for (int i = 0; i < 4; ++i) {
            std::uint8_t &p = dst[i * stride + j];
            p = clip_pixel(p + ((r[i] + 32) >> 6));
        }
    }
}

void idct8_1d(const int *in, int step, int *out, int ostep) {
    const int d0 = in[0 * step];
    const int d1 = in[1 * step];
    const int d2 = in[2 * step];
    const int d3 = in[3 * step];
    const int d4 = in[4 * step];
    const int d5 = in[5 * step];
    const int d6 = in[6 * step];
    const int d7 = in[7 * step];
    const int a0 = d0 + d4;
    const int a4 = d0 - d4;
    const int a2 = (d2 >> 1) - d6;
    const int a6 = d2 + (d6 >> 1);
    const int b0 = a0 + a6;
    const int b2 = a4 + a2;
    const int b4 = a4 - a2;
    const int b6 = a0 - a6;
    const int a1 = -d3 + d5 - d7 - (d7 >> 1);
    const int a3 = d1 + d7 - d3 - (d3 >> 1);
    const int a5 = -d1 + d7 + d5 + (d5 >> 1);
    const int a7 = d3 + d5 + d1 + (d1 >> 1);
    const int b1 = a1 + (a7 >> 2);
    const int b7 = a7 - (a1 >> 2);
    const int b3 = a3 + (a5 >> 2);
    const int b5 = (a3 >> 2) - a5;
    out[0 * ostep] = b0 + b7;
    out[1 * ostep] = b2 + b5;
    out[2 * ostep] = b4 + b3;
    out[3 * ostep] = b6 + b1;
    out[4 * ostep] = b6 - b1;
    out[5 * ostep] = b4 - b3;
    out[6 * ostep] = b2 - b5;
    out[7 * ostep] = b0 - b7;
}

void idct8_add(std::uint8_t *dst, int stride, const std::int32_t *c) {
    int in[64];
    int t[64];
    for (int i = 0; i < 64; ++i) {
        in[i] = c[i];
    }
    for (int i = 0; i < 8; ++i) {
        idct8_1d(in + i * 8, 1, t + i * 8, 1);
    }
    int r[8];
    for (int j = 0; j < 8; ++j) {
        idct8_1d(t + j, 8, r, 1);
        for (int i = 0; i < 8; ++i) {
            std::uint8_t &p = dst[i * stride + j];
            p = clip_pixel(p + ((r[i] + 32) >> 6));
        }
    }
}

void pred_nxn(std::uint8_t *dst, int stride, int n, int mode, const int *top, const int *left, bool has_top, bool has_left) {
    auto T = [&](int x) { return top[x]; };
    auto L = [&](int y) { return left[y]; };
    auto put = [&](int x, int y, int v) { dst[y * stride + x] = static_cast<std::uint8_t>(v); };
    switch (mode) {
    case 0:
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                put(x, y, T(x));
            }
        }
        break;
    case 1:
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                put(x, y, L(y));
            }
        }
        break;
    case 2: {
        int sum = 0;
        int v;
        const int shift = n == 4 ? 2 : 3;
        if (has_top && has_left) {
            for (int i = 0; i < n; ++i) {
                sum += T(i) + L(i);
            }
            v = (sum + n) >> (shift + 1);
        } else if (has_left) {
            for (int i = 0; i < n; ++i) {
                sum += L(i);
            }
            v = (sum + (n >> 1)) >> shift;
        } else if (has_top) {
            for (int i = 0; i < n; ++i) {
                sum += T(i);
            }
            v = (sum + (n >> 1)) >> shift;
        } else {
            v = 128;
        }
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                put(x, y, v);
            }
        }
        break;
    }
    case 3:
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                if (x == n - 1 && y == n - 1) {
                    put(x, y, (T(2 * n - 2) + 3 * T(2 * n - 1) + 2) >> 2);
                } else {
                    put(x, y, (T(x + y) + 2 * T(x + y + 1) + T(x + y + 2) + 2) >> 2);
                }
            }
        }
        break;
    case 4:
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                int v;
                if (x > y) {
                    v = (T(x - y - 2) + 2 * T(x - y - 1) + T(x - y) + 2) >> 2;
                } else if (x < y) {
                    v = (L(y - x - 2) + 2 * L(y - x - 1) + L(y - x) + 2) >> 2;
                } else {
                    v = (T(0) + 2 * T(-1) + L(0) + 2) >> 2;
                }
                put(x, y, v);
            }
        }
        break;
    case 5:
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                const int z = 2 * x - y;
                int v;
                if (z >= 0 && (z & 1) == 0) {
                    v = (T(x - (y >> 1) - 1) + T(x - (y >> 1)) + 1) >> 1;
                } else if (z >= 0) {
                    v = (T(x - (y >> 1) - 2) + 2 * T(x - (y >> 1) - 1) + T(x - (y >> 1)) + 2) >> 2;
                } else if (z == -1) {
                    v = (L(0) + 2 * L(-1) + T(0) + 2) >> 2;
                } else {
                    v = (L(y - 2 * x - 1) + 2 * L(y - 2 * x - 2) + L(y - 2 * x - 3) + 2) >> 2;
                }
                put(x, y, v);
            }
        }
        break;
    case 6:
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                const int z = 2 * y - x;
                int v;
                if (z >= 0 && (z & 1) == 0) {
                    v = (L(y - (x >> 1) - 1) + L(y - (x >> 1)) + 1) >> 1;
                } else if (z >= 0) {
                    v = (L(y - (x >> 1) - 2) + 2 * L(y - (x >> 1) - 1) + L(y - (x >> 1)) + 2) >> 2;
                } else if (z == -1) {
                    v = (L(0) + 2 * L(-1) + T(0) + 2) >> 2;
                } else {
                    v = (T(x - 2 * y - 1) + 2 * T(x - 2 * y - 2) + T(x - 2 * y - 3) + 2) >> 2;
                }
                put(x, y, v);
            }
        }
        break;
    case 7:
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                const int i = x + (y >> 1);
                int v;
                if ((y & 1) == 0) {
                    v = (T(i) + T(i + 1) + 1) >> 1;
                } else {
                    v = (T(i) + 2 * T(i + 1) + T(i + 2) + 2) >> 2;
                }
                put(x, y, v);
            }
        }
        break;
    case 8:
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                const int z = x + 2 * y;
                const int i = y + (x >> 1);
                int v;
                if (z > 2 * n - 3) {
                    v = L(n - 1);
                } else if (z == 2 * n - 3) {
                    v = (L(n - 2) + 3 * L(n - 1) + 2) >> 2;
                } else if ((z & 1) == 0) {
                    v = (L(i) + L(i + 1) + 1) >> 1;
                } else {
                    v = (L(i) + 2 * L(i + 1) + L(i + 2) + 2) >> 2;
                }
                put(x, y, v);
            }
        }
        break;
    default:
        break;
    }
}

const std::uint8_t *fetch_block(const std::uint8_t *plane, int stride, int pw, int ph, int x0, int y0, int bw, int bh,
                                std::uint8_t *buf, int &out_stride) {
    if (x0 >= 0 && y0 >= 0 && x0 + bw <= pw && y0 + bh <= ph) {
        out_stride = stride;
        return plane + static_cast<std::ptrdiff_t>(y0) * stride + x0;
    }
    for (int y = 0; y < bh; ++y) {
        const int sy = clip3(0, ph - 1, y0 + y);
        const std::uint8_t *row = plane + static_cast<std::ptrdiff_t>(sy) * stride;
        for (int x = 0; x < bw; ++x) {
            buf[y * bw + x] = row[clip3(0, pw - 1, x0 + x)];
        }
    }
    out_stride = bw;
    return buf;
}

inline int tap6(int a, int b, int c, int d, int e, int f) { return a - 5 * b + 20 * c + 20 * d - 5 * e + f; }

void luma_interp(const std::uint8_t *src, int ss, std::uint8_t *dst, int w, int h, int fx, int fy) {
    if (fx == 0 && fy == 0) {
        for (int y = 0; y < h; ++y) {
            std::memcpy(dst + y * 16, src + y * ss, static_cast<std::size_t>(w));
        }
        return;
    }
    std::uint8_t bplane[17 * 16];
    std::uint8_t hplane[16 * 17];
    std::uint8_t jplane[16 * 16];
    const bool need_b = fy == 0 ? true : (fx != 0);
    const bool need_h = fx == 0 ? true : (fy != 0 && fx != 2) || (fx != 0 && fy == 2);
    const bool need_j = fx == 2 ? fy != 0 : fy == 2;
    const int brows = (fy == 3) ? h + 1 : h;
    const int hcols = (fx == 3) ? w + 1 : w;
    if (need_b) {
        for (int y = 0; y < brows; ++y) {
            const std::uint8_t *s = src + y * ss;
            for (int x = 0; x < w; ++x) {
                const int v = tap6(s[x - 2], s[x - 1], s[x], s[x + 1], s[x + 2], s[x + 3]);
                bplane[y * 16 + x] = clip_pixel((v + 16) >> 5);
            }
        }
    }
    if (need_h) {
        for (int y = 0; y < h; ++y) {
            const std::uint8_t *s = src + y * ss;
            for (int x = 0; x < hcols; ++x) {
                const int v = tap6(s[x - 2 * ss], s[x - ss], s[x], s[x + ss], s[x + 2 * ss], s[x + 3 * ss]);
                hplane[y * 17 + x] = clip_pixel((v + 16) >> 5);
            }
        }
    }
    if (need_j) {
        int mid[21 * 16];
        for (int y = -2; y < h + 3; ++y) {
            const std::uint8_t *s = src + y * ss;
            for (int x = 0; x < w; ++x) {
                mid[(y + 2) * 16 + x] = tap6(s[x - 2], s[x - 1], s[x], s[x + 1], s[x + 2], s[x + 3]);
            }
        }
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const int *m = mid + (y + 2) * 16 + x;
                const int v = tap6(m[-32], m[-16], m[0], m[16], m[32], m[48]);
                jplane[y * 16 + x] = clip_pixel((v + 512) >> 10);
            }
        }
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int v;
            const int G = src[y * ss + x];
            switch (fy * 4 + fx) {
            case 1:
                v = (G + bplane[y * 16 + x] + 1) >> 1;
                break;
            case 2:
                v = bplane[y * 16 + x];
                break;
            case 3:
                v = (src[y * ss + x + 1] + bplane[y * 16 + x] + 1) >> 1;
                break;
            case 4:
                v = (G + hplane[y * 17 + x] + 1) >> 1;
                break;
            case 8:
                v = hplane[y * 17 + x];
                break;
            case 12:
                v = (src[(y + 1) * ss + x] + hplane[y * 17 + x] + 1) >> 1;
                break;
            case 5:
                v = (bplane[y * 16 + x] + hplane[y * 17 + x] + 1) >> 1;
                break;
            case 7:
                v = (bplane[y * 16 + x] + hplane[y * 17 + x + 1] + 1) >> 1;
                break;
            case 13:
                v = (bplane[(y + 1) * 16 + x] + hplane[y * 17 + x] + 1) >> 1;
                break;
            case 15:
                v = (bplane[(y + 1) * 16 + x] + hplane[y * 17 + x + 1] + 1) >> 1;
                break;
            case 6:
                v = (bplane[y * 16 + x] + jplane[y * 16 + x] + 1) >> 1;
                break;
            case 14:
                v = (bplane[(y + 1) * 16 + x] + jplane[y * 16 + x] + 1) >> 1;
                break;
            case 9:
                v = (hplane[y * 17 + x] + jplane[y * 16 + x] + 1) >> 1;
                break;
            case 11:
                v = (hplane[y * 17 + x + 1] + jplane[y * 16 + x] + 1) >> 1;
                break;
            case 10:
                v = jplane[y * 16 + x];
                break;
            default:
                v = G;
                break;
            }
            dst[y * 16 + x] = static_cast<std::uint8_t>(v);
        }
    }
}

void chroma_interp(const std::uint8_t *src, int ss, std::uint8_t *dst, int w, int h, int fx, int fy) {
    const int a = (8 - fx) * (8 - fy);
    const int b = fx * (8 - fy);
    const int c = (8 - fx) * fy;
    const int d = fx * fy;
    for (int y = 0; y < h; ++y) {
        const std::uint8_t *s0 = src + y * ss;
        const std::uint8_t *s1 = s0 + ss;
        for (int x = 0; x < w; ++x) {
            dst[y * 8 + x] = static_cast<std::uint8_t>((a * s0[x] + b * s0[x + 1] + c * s1[x] + d * s1[x + 1] + 32) >> 6);
        }
    }
}

}

void Decoder::dequant_block4(std::int32_t *dst, const std::int32_t *levels, int start, int count, int list, int qp) {
    std::memset(dst, 0, sizeof(std::int32_t) * 16);
    const std::int32_t *scale = dq4_[list][qp];
    for (int i = 0; i < count; ++i) {
        const std::int32_t c = levels[i];
        if (c != 0) {
            const int pos = zigzag_4x4[start + i];
            dst[pos] = static_cast<std::int32_t>((static_cast<std::int64_t>(c) * scale[pos] + 8) >> 4);
        }
    }
}

void Decoder::dequant_block8(std::int32_t *dst, const std::int32_t *levels, int list, int qp) {
    std::memset(dst, 0, sizeof(std::int32_t) * 64);
    const std::int32_t *scale = dq8_[list][qp];
    for (int i = 0; i < 64; ++i) {
        const std::int32_t c = levels[i];
        if (c != 0) {
            const int pos = zigzag_8x8[i];
            dst[pos] = static_cast<std::int32_t>((static_cast<std::int64_t>(c) * scale[pos] + 32) >> 6);
        }
    }
}

void Decoder::luma_dc_transform(MbWork &w, const std::int32_t *levels, int qp, int list) {
    int c[16];
    for (int i = 0; i < 16; ++i) {
        c[zigzag_4x4[i]] = levels[i];
    }
    int t[16];
    for (int i = 0; i < 4; ++i) {
        const int a = c[i * 4 + 0];
        const int b = c[i * 4 + 1];
        const int cc = c[i * 4 + 2];
        const int d = c[i * 4 + 3];
        t[i * 4 + 0] = a + b + cc + d;
        t[i * 4 + 1] = a + b - cc - d;
        t[i * 4 + 2] = a - b - cc + d;
        t[i * 4 + 3] = a - b + cc - d;
    }
    const std::int64_t scale = dq4_[list][qp][0];
    for (int j = 0; j < 4; ++j) {
        const int a = t[0 * 4 + j];
        const int b = t[1 * 4 + j];
        const int cc = t[2 * 4 + j];
        const int d = t[3 * 4 + j];
        const int f[4] = {a + b + cc + d, a + b - cc - d, a - b - cc + d, a - b + cc - d};
        for (int i = 0; i < 4; ++i) {
            const int blk = z_table_[i][j];
            if (!((w.luma_coded >> blk) & 1)) {
                std::memset(w.coef[blk], 0, sizeof(w.coef[blk]));
                w.luma_coded |= 1u << blk;
            }
            w.coef[blk][0] = static_cast<std::int32_t>((f[i] * scale + 32) >> 6);
        }
    }
}

void Decoder::chroma_dc_transform(MbWork &w, int plane, const std::int32_t *levels, int qp, int list) {
    const int c0 = levels[0];
    const int c1 = levels[1];
    const int c2 = levels[2];
    const int c3 = levels[3];
    const int f[4] = {c0 + c1 + c2 + c3, c0 - c1 + c2 - c3, c0 + c1 - c2 - c3, c0 - c1 - c2 + c3};
    const std::int64_t scale = dq4_[list][qp][0];
    for (int b = 0; b < 4; ++b) {
        if (!((w.chroma_coded[plane] >> b) & 1)) {
            std::memset(w.chroma[plane][b], 0, sizeof(w.chroma[plane][b]));
            w.chroma_coded[plane] |= 1u << b;
        }
        w.chroma[plane][b][0] = static_cast<std::int32_t>((f[b] * scale) >> 5);
    }
}

void Decoder::intra_luma4x4(MbWork &w, int blk) {
    const int bx = block_x(blk);
    const int by = block_y(blk);
    const bool constrained = pps_.constrained_intra_pred;
    auto mb_ok = [&](int mx, int my) {
        if (!mb_available(mx, my)) {
            return false;
        }
        return !constrained || mb_info_[static_cast<std::size_t>(my * mb_width_ + mx)].intra;
    };
    const bool left = bx > 0 || mb_ok(w.x - 1, w.y);
    const bool top = by > 0 || mb_ok(w.x, w.y - 1);
    bool topleft;
    if (bx > 0 && by > 0) {
        topleft = true;
    } else if (bx > 0) {
        topleft = mb_ok(w.x, w.y - 1);
    } else if (by > 0) {
        topleft = mb_ok(w.x - 1, w.y);
    } else {
        topleft = mb_ok(w.x - 1, w.y - 1);
    }
    bool topright;
    if (by == 0) {
        topright = bx < 3 ? mb_ok(w.x, w.y - 1) : mb_ok(w.x + 1, w.y - 1);
    } else if (bx == 3) {
        topright = false;
    } else {
        topright = z_table_[by - 1][bx + 1] < blk;
    }
    const int stride = cur_->stride[0];
    std::uint8_t *dst = cur_->plane[0].data() + static_cast<std::ptrdiff_t>(w.y * 16 + by * 4) * stride + w.x * 16 + bx * 4;
    int topbuf[9];
    int leftbuf[5];
    int *t = topbuf + 1;
    int *l = leftbuf + 1;
    if (top) {
        for (int i = 0; i < 4; ++i) {
            t[i] = dst[-stride + i];
        }
        if (topright) {
            for (int i = 4; i < 8; ++i) {
                t[i] = dst[-stride + i];
            }
        } else {
            for (int i = 4; i < 8; ++i) {
                t[i] = t[3];
            }
        }
    } else {
        for (int i = 0; i < 8; ++i) {
            t[i] = 128;
        }
    }
    if (left) {
        for (int i = 0; i < 4; ++i) {
            l[i] = dst[i * stride - 1];
        }
    } else {
        for (int i = 0; i < 4; ++i) {
            l[i] = 128;
        }
    }
    t[-1] = topleft ? dst[-stride - 1] : 128;
    l[-1] = t[-1];
    pred_nxn(dst, stride, 4, w.i4_modes[blk], t, l, top, left);
    if ((w.luma_coded >> blk) & 1) {
        idct4_add(dst, stride, w.coef[blk]);
    }
}

void Decoder::intra_luma8x8(MbWork &w, int b8) {
    const int bx = (b8 & 1) * 2;
    const int by = (b8 >> 1) * 2;
    const bool constrained = pps_.constrained_intra_pred;
    auto mb_ok = [&](int mx, int my) {
        if (!mb_available(mx, my)) {
            return false;
        }
        return !constrained || mb_info_[static_cast<std::size_t>(my * mb_width_ + mx)].intra;
    };
    const bool left = bx > 0 || mb_ok(w.x - 1, w.y);
    const bool top = by > 0 || mb_ok(w.x, w.y - 1);
    bool topleft;
    if (bx > 0 && by > 0) {
        topleft = true;
    } else if (bx > 0) {
        topleft = mb_ok(w.x, w.y - 1);
    } else if (by > 0) {
        topleft = mb_ok(w.x - 1, w.y);
    } else {
        topleft = mb_ok(w.x - 1, w.y - 1);
    }
    bool topright;
    if (b8 == 0) {
        topright = mb_ok(w.x, w.y - 1);
    } else if (b8 == 1) {
        topright = mb_ok(w.x + 1, w.y - 1);
    } else if (b8 == 2) {
        topright = true;
    } else {
        topright = false;
    }
    const int stride = cur_->stride[0];
    std::uint8_t *dst = cur_->plane[0].data() + static_cast<std::ptrdiff_t>(w.y * 16 + by * 4) * stride + w.x * 16 + bx * 4;
    int p_top[17];
    int p_left[9];
    int *t = p_top + 1;
    int *l = p_left + 1;
    if (top) {
        for (int i = 0; i < 8; ++i) {
            t[i] = dst[-stride + i];
        }
        for (int i = 8; i < 16; ++i) {
            t[i] = topright ? dst[-stride + i] : t[7];
        }
    }
    if (left) {
        for (int i = 0; i < 8; ++i) {
            l[i] = dst[i * stride - 1];
        }
    }
    const int tl = topleft ? dst[-stride - 1] : 0;
    int ft[17];
    int fl[9];
    int *qt = ft + 1;
    int *ql = fl + 1;
    if (top) {
        qt[0] = topleft ? (tl + 2 * t[0] + t[1] + 2) >> 2 : (3 * t[0] + t[1] + 2) >> 2;
        for (int x = 1; x < 15; ++x) {
            qt[x] = (t[x - 1] + 2 * t[x] + t[x + 1] + 2) >> 2;
        }
        qt[15] = (t[14] + 3 * t[15] + 2) >> 2;
    } else {
        for (int x = 0; x < 16; ++x) {
            qt[x] = 128;
        }
    }
    if (topleft) {
        if (!top || !left) {
            if (top) {
                qt[-1] = (3 * tl + t[0] + 2) >> 2;
            } else if (left) {
                qt[-1] = (3 * tl + l[0] + 2) >> 2;
            } else {
                qt[-1] = tl;
            }
        } else {
            qt[-1] = (t[0] + 2 * tl + l[0] + 2) >> 2;
        }
    } else {
        qt[-1] = 128;
    }
    if (left) {
        ql[0] = topleft ? (tl + 2 * l[0] + l[1] + 2) >> 2 : (3 * l[0] + l[1] + 2) >> 2;
        for (int y = 1; y < 7; ++y) {
            ql[y] = (l[y - 1] + 2 * l[y] + l[y + 1] + 2) >> 2;
        }
        ql[7] = (l[6] + 3 * l[7] + 2) >> 2;
    } else {
        for (int y = 0; y < 8; ++y) {
            ql[y] = 128;
        }
    }
    ql[-1] = qt[-1];
    pred_nxn(dst, stride, 8, w.i8_modes[b8], qt, ql, top, left);
    if ((w.luma_coded >> (b8 * 4)) & 1) {
        idct8_add(dst, stride, w.coef8[b8]);
    }
}

void Decoder::intra_luma16x16(MbWork &w) {
    const bool constrained = pps_.constrained_intra_pred;
    auto mb_ok = [&](int mx, int my) {
        if (!mb_available(mx, my)) {
            return false;
        }
        return !constrained || mb_info_[static_cast<std::size_t>(my * mb_width_ + mx)].intra;
    };
    const bool left = mb_ok(w.x - 1, w.y);
    const bool top = mb_ok(w.x, w.y - 1);
    const bool topleft = mb_ok(w.x - 1, w.y - 1);
    const int stride = cur_->stride[0];
    std::uint8_t *dst = cur_->plane[0].data() + static_cast<std::ptrdiff_t>(w.y * 16) * stride + w.x * 16;
    int tbuf[17];
    int lbuf[17];
    int *t = tbuf + 1;
    int *l = lbuf + 1;
    for (int i = 0; i < 16; ++i) {
        t[i] = top ? dst[-stride + i] : 128;
        l[i] = left ? dst[i * stride - 1] : 128;
    }
    t[-1] = l[-1] = topleft ? dst[-stride - 1] : 128;
    switch (w.i16_mode) {
    case 0:
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                dst[y * stride + x] = static_cast<std::uint8_t>(t[x]);
            }
        }
        break;
    case 1:
        for (int y = 0; y < 16; ++y) {
            std::memset(dst + y * stride, l[y], 16);
        }
        break;
    case 2: {
        int sum = 0;
        int v = 128;
        if (top && left) {
            for (int i = 0; i < 16; ++i) {
                sum += t[i] + l[i];
            }
            v = (sum + 16) >> 5;
        } else if (left) {
            for (int i = 0; i < 16; ++i) {
                sum += l[i];
            }
            v = (sum + 8) >> 4;
        } else if (top) {
            for (int i = 0; i < 16; ++i) {
                sum += t[i];
            }
            v = (sum + 8) >> 4;
        }
        for (int y = 0; y < 16; ++y) {
            std::memset(dst + y * stride, v, 16);
        }
        break;
    }
    default: {
        int H = 0;
        int V = 0;
        for (int i = 0; i < 8; ++i) {
            H += (i + 1) * (t[8 + i] - t[6 - i]);
            V += (i + 1) * (l[8 + i] - l[6 - i]);
        }
        const int a = 16 * (l[15] + t[15]);
        const int b = (5 * H + 32) >> 6;
        const int c = (5 * V + 32) >> 6;
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                dst[y * stride + x] = clip_pixel((a + b * (x - 7) + c * (y - 7) + 16) >> 5);
            }
        }
        break;
    }
    }
}

void Decoder::intra_chroma(MbWork &w) {
    const bool constrained = pps_.constrained_intra_pred;
    auto mb_ok = [&](int mx, int my) {
        if (!mb_available(mx, my)) {
            return false;
        }
        return !constrained || mb_info_[static_cast<std::size_t>(my * mb_width_ + mx)].intra;
    };
    const bool left = mb_ok(w.x - 1, w.y);
    const bool top = mb_ok(w.x, w.y - 1);
    const bool topleft = mb_ok(w.x - 1, w.y - 1);
    for (int p = 1; p < 3; ++p) {
        const int stride = cur_->stride[p];
        std::uint8_t *dst = cur_->plane[p].data() + static_cast<std::ptrdiff_t>(w.y * 8) * stride + w.x * 8;
        int tbuf[9];
        int lbuf[9];
        int *t = tbuf + 1;
        int *l = lbuf + 1;
        for (int i = 0; i < 8; ++i) {
            t[i] = top ? dst[-stride + i] : 128;
            l[i] = left ? dst[i * stride - 1] : 128;
        }
        t[-1] = l[-1] = topleft ? dst[-stride - 1] : 128;
        switch (w.chroma_mode) {
        case 0:
            for (int by = 0; by < 2; ++by) {
                for (int bx = 0; bx < 2; ++bx) {
                    int st = 0;
                    int sl = 0;
                    for (int i = 0; i < 4; ++i) {
                        st += t[bx * 4 + i];
                        sl += l[by * 4 + i];
                    }
                    int v = 128;
                    if (bx == by) {
                        if (top && left) {
                            v = (st + sl + 4) >> 3;
                        } else if (top) {
                            v = (st + 2) >> 2;
                        } else if (left) {
                            v = (sl + 2) >> 2;
                        }
                    } else if (bx == 1) {
                        if (top) {
                            v = (st + 2) >> 2;
                        } else if (left) {
                            v = (sl + 2) >> 2;
                        }
                    } else {
                        if (left) {
                            v = (sl + 2) >> 2;
                        } else if (top) {
                            v = (st + 2) >> 2;
                        }
                    }
                    for (int y = 0; y < 4; ++y) {
                        std::memset(dst + (by * 4 + y) * stride + bx * 4, v, 4);
                    }
                }
            }
            break;
        case 1:
            for (int y = 0; y < 8; ++y) {
                std::memset(dst + y * stride, l[y], 8);
            }
            break;
        case 2:
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    dst[y * stride + x] = static_cast<std::uint8_t>(t[x]);
                }
            }
            break;
        default: {
            int H = 0;
            int V = 0;
            for (int i = 0; i < 4; ++i) {
                H += (i + 1) * (t[4 + i] - t[2 - i]);
                V += (i + 1) * (l[4 + i] - l[2 - i]);
            }
            const int a = 16 * (l[7] + t[7]);
            const int b = (34 * H + 32) >> 6;
            const int c = (34 * V + 32) >> 6;
            for (int y = 0; y < 8; ++y) {
                for (int x = 0; x < 8; ++x) {
                    dst[y * stride + x] = clip_pixel((a + b * (x - 3) + c * (y - 3) + 16) >> 5);
                }
            }
            break;
        }
        }
    }
}

void Decoder::mc_block(int bx, int by, int bw, int bh) {
    const std::size_t g = static_cast<std::size_t>((work_y_ * 4 + by) * w4_ + work_x_ * 4 + bx);
    const int refs[2] = {cur_->ref_idx[0][g], cur_->ref_idx[1][g]};
    const int px = work_x_ * 16 + bx * 4;
    const int py = work_y_ * 16 + by * 4;
    const int w = bw * 4;
    const int h = bh * 4;
    std::uint8_t lp[2][16 * 16];
    std::uint8_t cp[2][2][8 * 8];
    std::uint8_t edge[21 * 21];
    for (int list = 0; list < 2; ++list) {
        if (refs[list] < 0) {
            continue;
        }
        const Picture *ref = ref_list_[list][refs[list]];
        const Mv mv = cur_->mv[list][g];
        const int fx = mv.x & 3;
        const int fy = mv.y & 3;
        const int ix = px + (mv.x >> 2);
        const int iy = py + (mv.y >> 2);
        int ss;
        const std::uint8_t *src = fetch_block(ref->plane[0].data(), ref->stride[0], ref->width, ref->height, ix - 2, iy - 2,
                                              w + 5, h + 5, edge, ss);
        luma_interp(src + 2 * ss + 2, ss, lp[list], w, h, fx, fy);
        const int cfx = mv.x & 7;
        const int cfy = mv.y & 7;
        const int cx = (px >> 1) + (mv.x >> 3);
        const int cy = (py >> 1) + (mv.y >> 3);
        for (int c = 0; c < 2; ++c) {
            const std::uint8_t *csrc = fetch_block(ref->plane[1 + c].data(), ref->stride[1 + c], ref->width / 2,
                                                   ref->height / 2, cx, cy, w / 2 + 1, h / 2 + 1, edge, ss);
            chroma_interp(csrc, ss, cp[list][c], w / 2, h / 2, cfx, cfy);
        }
    }
    std::uint8_t *dy = cur_->plane[0].data() + static_cast<std::ptrdiff_t>(py) * cur_->stride[0] + px;
    std::uint8_t *dc[2] = {cur_->plane[1].data() + static_cast<std::ptrdiff_t>(py / 2) * cur_->stride[1] + px / 2,
                           cur_->plane[2].data() + static_cast<std::ptrdiff_t>(py / 2) * cur_->stride[2] + px / 2};
    const int ys = cur_->stride[0];
    const int cs = cur_->stride[1];
    const bool bi = refs[0] >= 0 && refs[1] >= 0;
    const int single = refs[0] >= 0 ? 0 : 1;
    if (weight_mode_ == 0 || (weight_mode_ == 2 && !bi)) {
        if (bi) {
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    dy[y * ys + x] = static_cast<std::uint8_t>((lp[0][y * 16 + x] + lp[1][y * 16 + x] + 1) >> 1);
                }
            }
            for (int c = 0; c < 2; ++c) {
                for (int y = 0; y < h / 2; ++y) {
                    for (int x = 0; x < w / 2; ++x) {
                        dc[c][y * cs + x] = static_cast<std::uint8_t>((cp[0][c][y * 8 + x] + cp[1][c][y * 8 + x] + 1) >> 1);
                    }
                }
            }
        } else {
            for (int y = 0; y < h; ++y) {
                std::memcpy(dy + y * ys, lp[single] + y * 16, static_cast<std::size_t>(w));
            }
            for (int c = 0; c < 2; ++c) {
                for (int y = 0; y < h / 2; ++y) {
                    std::memcpy(dc[c] + y * cs, cp[single][c] + y * 8, static_cast<std::size_t>(w / 2));
                }
            }
        }
        return;
    }
    if (weight_mode_ == 2) {
        const int w0 = implicit_w_[refs[0]][refs[1]];
        const int w1 = 64 - w0;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                dy[y * ys + x] = clip_pixel((lp[0][y * 16 + x] * w0 + lp[1][y * 16 + x] * w1 + 32) >> 6);
            }
        }
        for (int c = 0; c < 2; ++c) {
            for (int y = 0; y < h / 2; ++y) {
                for (int x = 0; x < w / 2; ++x) {
                    dc[c][y * cs + x] = clip_pixel((cp[0][c][y * 8 + x] * w0 + cp[1][c][y * 8 + x] * w1 + 32) >> 6);
                }
            }
        }
        return;
    }
    const SliceHeader &sh = sh_;
    if (bi) {
        const int ld = sh.luma_log2_denom;
        const int w0 = sh.luma_weight[0][refs[0]];
        const int w1 = sh.luma_weight[1][refs[1]];
        const int o = (sh.luma_offset[0][refs[0]] + sh.luma_offset[1][refs[1]] + 1) >> 1;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                dy[y * ys + x] = clip_pixel(((lp[0][y * 16 + x] * w0 + lp[1][y * 16 + x] * w1 + (1 << ld)) >> (ld + 1)) + o);
            }
        }
        const int cd = sh.chroma_log2_denom;
        for (int c = 0; c < 2; ++c) {
            const int cw0 = sh.chroma_weight[0][refs[0]][c];
            const int cw1 = sh.chroma_weight[1][refs[1]][c];
            const int co = (sh.chroma_offset[0][refs[0]][c] + sh.chroma_offset[1][refs[1]][c] + 1) >> 1;
            for (int y = 0; y < h / 2; ++y) {
                for (int x = 0; x < w / 2; ++x) {
                    dc[c][y * cs + x] =
                        clip_pixel(((cp[0][c][y * 8 + x] * cw0 + cp[1][c][y * 8 + x] * cw1 + (1 << cd)) >> (cd + 1)) + co);
                }
            }
        }
        return;
    }
    const int r = refs[single];
    const int ld = sh.luma_log2_denom;
    const int lw = sh.luma_weight[single][r];
    const int lo = sh.luma_offset[single][r];
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int p = lp[single][y * 16 + x];
            dy[y * ys + x] = clip_pixel(ld >= 1 ? ((p * lw + (1 << (ld - 1))) >> ld) + lo : p * lw + lo);
        }
    }
    const int cd = sh.chroma_log2_denom;
    for (int c = 0; c < 2; ++c) {
        const int cw = sh.chroma_weight[single][r][c];
        const int co = sh.chroma_offset[single][r][c];
        for (int y = 0; y < h / 2; ++y) {
            for (int x = 0; x < w / 2; ++x) {
                const int p = cp[single][c][y * 8 + x];
                dc[c][y * cs + x] = clip_pixel(cd >= 1 ? ((p * cw + (1 << (cd - 1))) >> cd) + co : p * cw + co);
            }
        }
    }
}

void Decoder::inter_pred(MbWork &w) {
    auto same = [&](int ax, int ay, int bx, int by) {
        const std::size_t ga = static_cast<std::size_t>((w.y * 4 + ay) * w4_ + w.x * 4 + ax);
        const std::size_t gb = static_cast<std::size_t>((w.y * 4 + by) * w4_ + w.x * 4 + bx);
        for (int l = 0; l < 2; ++l) {
            if (cur_->ref_idx[l][ga] != cur_->ref_idx[l][gb]) {
                return false;
            }
            if (cur_->ref_idx[l][ga] >= 0 && !(cur_->mv[l][ga] == cur_->mv[l][gb])) {
                return false;
            }
        }
        return true;
    };
    auto direct8 = [&](int b8) {
        const int ox = (b8 & 1) * 2;
        const int oy = (b8 >> 1) * 2;
        if (same(ox, oy, ox + 1, oy) && same(ox, oy, ox, oy + 1) && same(ox, oy, ox + 1, oy + 1)) {
            mc_block(ox, oy, 2, 2);
        } else {
            for (int s = 0; s < 4; ++s) {
                mc_block(ox + (s & 1), oy + (s >> 1), 1, 1);
            }
        }
    };
    if (w.kind == MB_PSKIP) {
        mc_block(0, 0, 4, 4);
        return;
    }
    if (w.kind == MB_BSKIP || w.kind == MB_BDIRECT) {
        bool uniform = true;
        for (int by = 0; by < 4 && uniform; ++by) {
            for (int bx = 0; bx < 4 && uniform; ++bx) {
                uniform = same(0, 0, bx, by);
            }
        }
        if (uniform) {
            mc_block(0, 0, 4, 4);
        } else {
            for (int b8 = 0; b8 < 4; ++b8) {
                direct8(b8);
            }
        }
        return;
    }
    switch (w.part) {
    case 0:
        mc_block(0, 0, 4, 4);
        break;
    case 1:
        mc_block(0, 0, 4, 2);
        mc_block(0, 2, 4, 2);
        break;
    case 2:
        mc_block(0, 0, 2, 4);
        mc_block(2, 0, 2, 4);
        break;
    default:
        for (int b8 = 0; b8 < 4; ++b8) {
            const int ox = (b8 & 1) * 2;
            const int oy = (b8 >> 1) * 2;
            if (w.sub_direct[b8]) {
                direct8(b8);
                continue;
            }
            switch (w.sub_shape[b8]) {
            case 0:
                mc_block(ox, oy, 2, 2);
                break;
            case 1:
                mc_block(ox, oy, 2, 1);
                mc_block(ox, oy + 1, 2, 1);
                break;
            case 2:
                mc_block(ox, oy, 1, 2);
                mc_block(ox + 1, oy, 1, 2);
                break;
            default:
                for (int s = 0; s < 4; ++s) {
                    mc_block(ox + (s & 1), oy + (s >> 1), 1, 1);
                }
                break;
            }
        }
        break;
    }
}

void Decoder::add_residual(MbWork &w) {
    const int ys = cur_->stride[0];
    std::uint8_t *base = cur_->plane[0].data() + static_cast<std::ptrdiff_t>(w.y * 16) * ys + w.x * 16;
    if (w.luma_coded) {
        if (w.t8x8) {
            for (int b8 = 0; b8 < 4; ++b8) {
                if ((w.luma_coded >> (b8 * 4)) & 1) {
                    idct8_add(base + (b8 >> 1) * 8 * ys + (b8 & 1) * 8, ys, w.coef8[b8]);
                }
            }
        } else {
            for (int blk = 0; blk < 16; ++blk) {
                if ((w.luma_coded >> blk) & 1) {
                    idct4_add(base + block_y(blk) * 4 * ys + block_x(blk) * 4, ys, w.coef[blk]);
                }
            }
        }
    }
}

void Decoder::reconstruct(MbWork &w) {
    if (w.kind == MB_IPCM) {
        for (int y = 0; y < 16; ++y) {
            std::memcpy(cur_->plane[0].data() + static_cast<std::ptrdiff_t>(w.y * 16 + y) * cur_->stride[0] + w.x * 16,
                        w.pcm + y * 16, 16);
        }
        for (int c = 0; c < 2; ++c) {
            for (int y = 0; y < 8; ++y) {
                std::memcpy(cur_->plane[1 + c].data() + static_cast<std::ptrdiff_t>(w.y * 8 + y) * cur_->stride[1 + c] + w.x * 8,
                            w.pcm + 256 + c * 64 + y * 8, 8);
            }
        }
        return;
    }
    if (w.intra) {
        if (w.kind == MB_I4x4) {
            for (int blk = 0; blk < 16; ++blk) {
                intra_luma4x4(w, blk);
            }
        } else if (w.kind == MB_I8x8) {
            for (int b8 = 0; b8 < 4; ++b8) {
                intra_luma8x8(w, b8);
            }
        } else {
            intra_luma16x16(w);
            add_residual(w);
        }
        intra_chroma(w);
    } else {
        inter_pred(w);
        add_residual(w);
    }
    for (int c = 0; c < 2; ++c) {
        if (!w.chroma_coded[c]) {
            continue;
        }
        const int cs = cur_->stride[1 + c];
        std::uint8_t *base = cur_->plane[1 + c].data() + static_cast<std::ptrdiff_t>(w.y * 8) * cs + w.x * 8;
        for (int b = 0; b < 4; ++b) {
            if ((w.chroma_coded[c] >> b) & 1) {
                idct4_add(base + (b >> 1) * 4 * cs + (b & 1) * 4, cs, w.chroma[c][b]);
            }
        }
    }
}

}
