#pragma once

#include <string_view>

namespace nx {

enum class SampleFormat {
    NONE = -1,
    U8,
    S16,
    S32,
    FLT,
    DBL,
    U8P,
    S16P,
    S32P,
    FLTP,
    DBLP,
};

std::string_view get_sample_fmt_name(SampleFormat format);
int get_bytes_per_sample(SampleFormat format);
bool sample_fmt_is_planar(SampleFormat format);
SampleFormat get_packed_sample_fmt(SampleFormat format);
SampleFormat get_planar_sample_fmt(SampleFormat format);

}
