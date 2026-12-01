#include "libnxutil/channel_layout.hpp"
#include "libnxutil/dict.hpp"
#include "libnxutil/nxutil.hpp"
#include "libnxutil/pixfmt.hpp"
#include "libnxutil/rational.hpp"
#include "libnxutil/samplefmt.hpp"

#include <algorithm>

namespace nx {

std::string_view get_media_type_string(MediaType type) {
    switch (type) {
    case MediaType::VIDEO:
        return "video";
    case MediaType::AUDIO:
        return "audio";
    case MediaType::DATA:
        return "data";
    case MediaType::SUBTITLE:
        return "subtitle";
    case MediaType::ATTACHMENT:
        return "attachment";
    case MediaType::UNKNOWN:
        break;
    }
    return "unknown";
}

std::int64_t rescale(std::int64_t a, std::int64_t b, std::int64_t c) {
    if (a == NOPTS_VALUE || c == 0) {
        return NOPTS_VALUE;
    }
    const long double r = static_cast<long double>(a) * static_cast<long double>(b) / static_cast<long double>(c);
    return static_cast<std::int64_t>(r >= 0 ? r + 0.5L : r - 0.5L);
}

std::int64_t rescale_q(std::int64_t a, Rational bq, Rational cq) {
    return rescale(a, static_cast<std::int64_t>(bq.num) * cq.den, static_cast<std::int64_t>(cq.num) * bq.den);
}

std::string_view get_pix_fmt_name(PixelFormat format) {
    switch (format) {
    case PixelFormat::YUV420P:
        return "yuv420p";
    case PixelFormat::YUYV422:
        return "yuyv422";
    case PixelFormat::RGB24:
        return "rgb24";
    case PixelFormat::BGR24:
        return "bgr24";
    case PixelFormat::YUV422P:
        return "yuv422p";
    case PixelFormat::YUV444P:
        return "yuv444p";
    case PixelFormat::GRAY8:
        return "gray";
    case PixelFormat::PAL8:
        return "pal8";
    case PixelFormat::NV12:
        return "nv12";
    case PixelFormat::ARGB:
        return "argb";
    case PixelFormat::RGBA:
        return "rgba";
    case PixelFormat::ABGR:
        return "abgr";
    case PixelFormat::BGRA:
        return "bgra";
    case PixelFormat::RGB565LE:
        return "rgb565le";
    case PixelFormat::RGB555LE:
        return "rgb555le";
    case PixelFormat::YUV420P10LE:
        return "yuv420p10le";
    case PixelFormat::VIDEOTOOLBOX:
        return "videotoolbox_vld";
    case PixelFormat::NONE:
        break;
    }
    return "none";
}

int pix_fmt_bytes_per_pixel(PixelFormat format) {
    switch (format) {
    case PixelFormat::GRAY8:
    case PixelFormat::PAL8:
    case PixelFormat::YUV420P:
    case PixelFormat::YUV422P:
    case PixelFormat::YUV444P:
    case PixelFormat::NV12:
        return 1;
    case PixelFormat::YUYV422:
    case PixelFormat::RGB565LE:
    case PixelFormat::RGB555LE:
    case PixelFormat::YUV420P10LE:
        return 2;
    case PixelFormat::RGB24:
    case PixelFormat::BGR24:
        return 3;
    case PixelFormat::ARGB:
    case PixelFormat::RGBA:
    case PixelFormat::ABGR:
    case PixelFormat::BGRA:
        return 4;
    case PixelFormat::VIDEOTOOLBOX:
    case PixelFormat::NONE:
        break;
    }
    return 0;
}

bool pix_fmt_is_hwaccel(PixelFormat format) {
    return format == PixelFormat::VIDEOTOOLBOX;
}

std::string_view get_sample_fmt_name(SampleFormat format) {
    switch (format) {
    case SampleFormat::U8:
        return "u8";
    case SampleFormat::S16:
        return "s16";
    case SampleFormat::S32:
        return "s32";
    case SampleFormat::FLT:
        return "flt";
    case SampleFormat::DBL:
        return "dbl";
    case SampleFormat::U8P:
        return "u8p";
    case SampleFormat::S16P:
        return "s16p";
    case SampleFormat::S32P:
        return "s32p";
    case SampleFormat::FLTP:
        return "fltp";
    case SampleFormat::DBLP:
        return "dblp";
    case SampleFormat::NONE:
        break;
    }
    return "none";
}

int get_bytes_per_sample(SampleFormat format) {
    switch (format) {
    case SampleFormat::U8:
    case SampleFormat::U8P:
        return 1;
    case SampleFormat::S16:
    case SampleFormat::S16P:
        return 2;
    case SampleFormat::S32:
    case SampleFormat::S32P:
    case SampleFormat::FLT:
    case SampleFormat::FLTP:
        return 4;
    case SampleFormat::DBL:
    case SampleFormat::DBLP:
        return 8;
    case SampleFormat::NONE:
        break;
    }
    return 0;
}

bool sample_fmt_is_planar(SampleFormat format) {
    return format == SampleFormat::U8P || format == SampleFormat::S16P || format == SampleFormat::S32P ||
           format == SampleFormat::FLTP || format == SampleFormat::DBLP;
}

SampleFormat get_packed_sample_fmt(SampleFormat format) {
    switch (format) {
    case SampleFormat::U8P:
        return SampleFormat::U8;
    case SampleFormat::S16P:
        return SampleFormat::S16;
    case SampleFormat::S32P:
        return SampleFormat::S32;
    case SampleFormat::FLTP:
        return SampleFormat::FLT;
    case SampleFormat::DBLP:
        return SampleFormat::DBL;
    default:
        return format;
    }
}

SampleFormat get_planar_sample_fmt(SampleFormat format) {
    switch (format) {
    case SampleFormat::U8:
        return SampleFormat::U8P;
    case SampleFormat::S16:
        return SampleFormat::S16P;
    case SampleFormat::S32:
        return SampleFormat::S32P;
    case SampleFormat::FLT:
        return SampleFormat::FLTP;
    case SampleFormat::DBL:
        return SampleFormat::DBLP;
    default:
        return format;
    }
}

ChannelLayout channel_layout_default(int nb_channels) {
    switch (nb_channels) {
    case 1:
        return {1, CH_LAYOUT_MONO};
    case 2:
        return {2, CH_LAYOUT_STEREO};
    case 6:
        return {6, CH_LAYOUT_5POINT1};
    default:
        return {nb_channels, 0};
    }
}

void Dictionary::set(const std::string &key, const std::string &value) {
    auto found = std::find_if(entries_.begin(), entries_.end(), [&](const auto &e) { return e.first == key; });
    if (found != entries_.end()) {
        found->second = value;
    } else {
        entries_.emplace_back(key, value);
    }
}

std::optional<std::string> Dictionary::get(const std::string &key) const {
    auto found = std::find_if(entries_.begin(), entries_.end(), [&](const auto &e) { return e.first == key; });
    if (found == entries_.end()) {
        return std::nullopt;
    }
    return found->second;
}

}
