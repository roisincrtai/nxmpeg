#pragma once

#include "libnxcodec/codec_id.hpp"
#include "libnxutil/channel_layout.hpp"
#include "libnxutil/nxutil.hpp"
#include "libnxutil/rational.hpp"

#include <cstdint>
#include <vector>

namespace nx {

struct CodecParameters {
    MediaType codec_type = MediaType::UNKNOWN;
    CodecID codec_id = CodecID::NONE;
    std::uint32_t codec_tag = 0;
    std::vector<std::uint8_t> extradata;
    int format = -1;
    std::int64_t bit_rate = 0;
    int bits_per_coded_sample = 0;
    int bits_per_raw_sample = 0;
    int profile = -1;
    int level = -1;

    int width = 0;
    int height = 0;
    Rational sample_aspect_ratio{0, 1};
    Rational framerate{0, 1};

    ChannelLayout ch_layout;
    int sample_rate = 0;
    int block_align = 0;
    int frame_size = 0;
};

}
