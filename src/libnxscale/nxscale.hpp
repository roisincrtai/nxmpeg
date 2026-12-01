#pragma once

#include "libnxutil/frame.hpp"
#include "libnxutil/pixfmt.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace nx {

constexpr int SCALE_FAST_BILINEAR = 1;
constexpr int SCALE_BILINEAR = 2;
constexpr int SCALE_POINT = 0x10;

class ScaleContext {
public:
    static std::unique_ptr<ScaleContext> get_context(int src_w, int src_h, PixelFormat src_format, int dst_w, int dst_h,
                                                     PixelFormat dst_format, int flags);
    static bool is_supported_input(PixelFormat format);
    static bool is_supported_output(PixelFormat format);

    int scale_frame(Frame &dst, const Frame &src);

private:
    ScaleContext() = default;

    void to_bgra(const Frame &src, std::vector<std::uint32_t> &out) const;

    int src_w_ = 0;
    int src_h_ = 0;
    PixelFormat src_format_ = PixelFormat::NONE;
    int dst_w_ = 0;
    int dst_h_ = 0;
    PixelFormat dst_format_ = PixelFormat::NONE;
    int flags_ = 0;
    std::vector<std::uint32_t> work_;
};

}
