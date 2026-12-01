#pragma once

#include "libnxutil/channel_layout.hpp"
#include "libnxutil/dict.hpp"
#include "libnxutil/nxutil.hpp"
#include "libnxutil/rational.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace nx {

constexpr int NUM_DATA_POINTERS = 8;

struct HWFramesContext;

struct Frame {
    std::array<std::vector<std::uint8_t>, NUM_DATA_POINTERS> data;
    std::array<int, NUM_DATA_POINTERS> linesize{};

    int width = 0;
    int height = 0;
    int nb_samples = 0;
    int format = -1;
    bool key_frame = false;
    Rational sample_aspect_ratio{0, 1};

    std::int64_t pts = NOPTS_VALUE;
    std::int64_t pkt_dts = NOPTS_VALUE;
    std::int64_t duration = 0;
    Rational time_base{0, 1};

    int sample_rate = 0;
    ChannelLayout ch_layout;

    Dictionary metadata;

    std::shared_ptr<HWFramesContext> hw_frames_ctx;
    std::shared_ptr<void> hw_surface;

    int get_buffer();
    void unref();
};

}
