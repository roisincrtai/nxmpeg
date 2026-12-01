#include "libnxscale/nxscale.hpp"
#include "libnxutil/error.hpp"

#include <algorithm>
#include <cstring>

namespace nx {

namespace {

std::uint32_t pack(int r, int g, int b, int a = 255) {
    return static_cast<std::uint32_t>(std::clamp(a, 0, 255)) << 24 | static_cast<std::uint32_t>(std::clamp(r, 0, 255)) << 16 |
           static_cast<std::uint32_t>(std::clamp(g, 0, 255)) << 8 | static_cast<std::uint32_t>(std::clamp(b, 0, 255));
}

std::uint32_t yuv(int y, int u, int v) {
    const int c = y - 16;
    const int d = u - 128;
    const int e = v - 128;
    return pack((298 * c + 409 * e + 128) >> 8, (298 * c - 100 * d - 208 * e + 128) >> 8, (298 * c + 516 * d + 128) >> 8);
}

std::uint16_t le16(const std::uint8_t *p) {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

}

bool ScaleContext::is_supported_input(PixelFormat f) {
    switch (f) {
    case PixelFormat::YUV420P:
    case PixelFormat::YUV422P:
    case PixelFormat::YUV444P:
    case PixelFormat::NV12:
    case PixelFormat::YUYV422:
    case PixelFormat::GRAY8:
    case PixelFormat::PAL8:
    case PixelFormat::RGB24:
    case PixelFormat::BGR24:
    case PixelFormat::RGBA:
    case PixelFormat::BGRA:
    case PixelFormat::ARGB:
    case PixelFormat::ABGR:
    case PixelFormat::RGB565LE:
    case PixelFormat::RGB555LE:
        return true;
    default:
        return false;
    }
}

bool ScaleContext::is_supported_output(PixelFormat f) {
    return f == PixelFormat::BGRA || f == PixelFormat::RGBA;
}

std::unique_ptr<ScaleContext> ScaleContext::get_context(int src_w, int src_h, PixelFormat src_format, int dst_w, int dst_h,
                                                        PixelFormat dst_format, int flags) {
    if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0 || !is_supported_input(src_format) ||
        !is_supported_output(dst_format)) {
        return nullptr;
    }
    std::unique_ptr<ScaleContext> c(new ScaleContext());
    c->src_w_ = src_w;
    c->src_h_ = src_h;
    c->src_format_ = src_format;
    c->dst_w_ = dst_w;
    c->dst_h_ = dst_h;
    c->dst_format_ = dst_format;
    c->flags_ = flags;
    return c;
}

void ScaleContext::to_bgra(const Frame &src, std::vector<std::uint32_t> &out) const {
    const int w = src_w_;
    const int h = src_h_;
    out.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h));
    for (int y = 0; y < h; ++y) {
        const std::uint8_t *row = src.data[0].data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(src.linesize[0]);
        std::uint32_t *dst = out.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        switch (src_format_) {
        case PixelFormat::YUV420P:
        case PixelFormat::YUV422P:
        case PixelFormat::YUV444P: {
            const int cy = src_format_ == PixelFormat::YUV420P ? y / 2 : y;
            const int shift = src_format_ == PixelFormat::YUV444P ? 0 : 1;
            const std::uint8_t *u = src.data[1].data() + static_cast<std::size_t>(cy) * static_cast<std::size_t>(src.linesize[1]);
            const std::uint8_t *v = src.data[2].data() + static_cast<std::size_t>(cy) * static_cast<std::size_t>(src.linesize[2]);
            for (int x = 0; x < w; ++x) {
                dst[x] = yuv(row[x], u[x >> shift], v[x >> shift]);
            }
            break;
        }
        case PixelFormat::NV12: {
            const std::uint8_t *uv = src.data[1].data() + static_cast<std::size_t>(y / 2) * static_cast<std::size_t>(src.linesize[1]);
            for (int x = 0; x < w; ++x) {
                dst[x] = yuv(row[x], uv[(x & ~1)], uv[(x & ~1) + 1]);
            }
            break;
        }
        case PixelFormat::YUYV422:
            for (int x = 0; x < w; ++x) {
                const std::uint8_t *p = row + (x & ~1) * 2;
                dst[x] = yuv(row[x * 2], p[1], p[3]);
            }
            break;
        case PixelFormat::GRAY8:
            for (int x = 0; x < w; ++x) {
                dst[x] = pack(row[x], row[x], row[x]);
            }
            break;
        case PixelFormat::PAL8: {
            const std::uint8_t *pal = src.data[1].data();
            for (int x = 0; x < w; ++x) {
                std::uint32_t c = 0;
                if (src.data[1].size() >= 1024) {
                    std::memcpy(&c, pal + row[x] * 4, 4);
                }
                dst[x] = c | 0xff000000u;
            }
            break;
        }
        case PixelFormat::RGB24:
            for (int x = 0; x < w; ++x) {
                dst[x] = pack(row[x * 3], row[x * 3 + 1], row[x * 3 + 2]);
            }
            break;
        case PixelFormat::BGR24:
            for (int x = 0; x < w; ++x) {
                dst[x] = pack(row[x * 3 + 2], row[x * 3 + 1], row[x * 3]);
            }
            break;
        case PixelFormat::RGBA:
            for (int x = 0; x < w; ++x) {
                dst[x] = pack(row[x * 4], row[x * 4 + 1], row[x * 4 + 2], row[x * 4 + 3]);
            }
            break;
        case PixelFormat::BGRA:
            for (int x = 0; x < w; ++x) {
                dst[x] = pack(row[x * 4 + 2], row[x * 4 + 1], row[x * 4], row[x * 4 + 3]);
            }
            break;
        case PixelFormat::ARGB:
            for (int x = 0; x < w; ++x) {
                dst[x] = pack(row[x * 4 + 1], row[x * 4 + 2], row[x * 4 + 3], row[x * 4]);
            }
            break;
        case PixelFormat::ABGR:
            for (int x = 0; x < w; ++x) {
                dst[x] = pack(row[x * 4 + 3], row[x * 4 + 2], row[x * 4 + 1], row[x * 4]);
            }
            break;
        case PixelFormat::RGB565LE:
            for (int x = 0; x < w; ++x) {
                const std::uint16_t c = le16(row + x * 2);
                const int r = (c >> 11) & 31;
                const int g = (c >> 5) & 63;
                const int b = c & 31;
                dst[x] = pack((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2));
            }
            break;
        case PixelFormat::RGB555LE:
            for (int x = 0; x < w; ++x) {
                const std::uint16_t c = le16(row + x * 2);
                const int r = (c >> 10) & 31;
                const int g = (c >> 5) & 31;
                const int b = c & 31;
                dst[x] = pack((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2));
            }
            break;
        default:
            std::fill(dst, dst + w, 0xff000000u);
            break;
        }
    }
}

int ScaleContext::scale_frame(Frame &dst, const Frame &src) {
    if (src.width != src_w_ || src.height != src_h_ || static_cast<PixelFormat>(src.format) != src_format_) {
        return ERROR_EINVAL;
    }
    to_bgra(src, work_);
    dst.unref();
    dst.width = dst_w_;
    dst.height = dst_h_;
    dst.format = static_cast<int>(dst_format_);
    dst.pts = src.pts;
    dst.duration = src.duration;
    dst.time_base = src.time_base;
    dst.key_frame = src.key_frame;
    const int ret = dst.get_buffer();
    if (ret < 0) {
        return ret;
    }
    const bool bilinear = (flags_ & (SCALE_BILINEAR | SCALE_FAST_BILINEAR)) && (dst_w_ != src_w_ || dst_h_ != src_h_);
    for (int y = 0; y < dst_h_; ++y) {
        auto *out = reinterpret_cast<std::uint32_t *>(dst.data[0].data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(dst.linesize[0]));
        if (!bilinear) {
            const int sy = std::min(src_h_ - 1, static_cast<int>(static_cast<std::int64_t>(y) * src_h_ / dst_h_));
            for (int x = 0; x < dst_w_; ++x) {
                const int sx = std::min(src_w_ - 1, static_cast<int>(static_cast<std::int64_t>(x) * src_w_ / dst_w_));
                out[x] = work_[static_cast<std::size_t>(sy) * static_cast<std::size_t>(src_w_) + static_cast<std::size_t>(sx)];
            }
        } else {
            const float fy = std::max(0.0f, (y + 0.5f) * src_h_ / dst_h_ - 0.5f);
            const int y0 = std::min(src_h_ - 1, static_cast<int>(fy));
            const int y1 = std::min(src_h_ - 1, y0 + 1);
            const float ty = fy - static_cast<float>(y0);
            for (int x = 0; x < dst_w_; ++x) {
                const float fx = std::max(0.0f, (x + 0.5f) * src_w_ / dst_w_ - 0.5f);
                const int x0 = std::min(src_w_ - 1, static_cast<int>(fx));
                const int x1 = std::min(src_w_ - 1, x0 + 1);
                const float tx = fx - static_cast<float>(x0);
                const std::uint32_t c00 = work_[static_cast<std::size_t>(y0) * src_w_ + x0];
                const std::uint32_t c01 = work_[static_cast<std::size_t>(y0) * src_w_ + x1];
                const std::uint32_t c10 = work_[static_cast<std::size_t>(y1) * src_w_ + x0];
                const std::uint32_t c11 = work_[static_cast<std::size_t>(y1) * src_w_ + x1];
                std::uint32_t result = 0;
                for (int shift = 0; shift < 32; shift += 8) {
                    const float a = static_cast<float>((c00 >> shift) & 0xff) * (1 - tx) + static_cast<float>((c01 >> shift) & 0xff) * tx;
                    const float b = static_cast<float>((c10 >> shift) & 0xff) * (1 - tx) + static_cast<float>((c11 >> shift) & 0xff) * tx;
                    result |= static_cast<std::uint32_t>(std::clamp(a * (1 - ty) + b * ty + 0.5f, 0.0f, 255.0f)) << shift;
                }
                out[x] = result;
            }
        }
        if (dst_format_ == PixelFormat::RGBA) {
            for (int x = 0; x < dst_w_; ++x) {
                const std::uint32_t c = out[x];
                std::uint8_t *p = reinterpret_cast<std::uint8_t *>(&out[x]);
                p[0] = static_cast<std::uint8_t>((c >> 16) & 0xff);
                p[1] = static_cast<std::uint8_t>((c >> 8) & 0xff);
                p[2] = static_cast<std::uint8_t>(c & 0xff);
                p[3] = static_cast<std::uint8_t>(c >> 24);
            }
        }
    }
    return 0;
}

}
