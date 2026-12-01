#pragma once

#include <string_view>

namespace nx {

enum class PixelFormat {
    NONE = -1,
    YUV420P,
    YUYV422,
    RGB24,
    BGR24,
    YUV422P,
    YUV444P,
    GRAY8,
    PAL8,
    NV12,
    ARGB,
    RGBA,
    ABGR,
    BGRA,
    RGB565LE,
    RGB555LE,
    YUV420P10LE,
    VIDEOTOOLBOX,
};

std::string_view get_pix_fmt_name(PixelFormat format);
int pix_fmt_bytes_per_pixel(PixelFormat format);
bool pix_fmt_is_hwaccel(PixelFormat format);

}
