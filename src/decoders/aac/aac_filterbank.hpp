#pragma once

#include "decoders/aac/aac_channel.hpp"
#include "decoders/aac/aac_imdct.hpp"

#include <array>

namespace nx::aac {

struct ChannelState {
    std::array<float, frame_length> overlap{};
    int previous_shape = 0;

    void reset() {
        overlap.fill(0.0f);
        previous_shape = 0;
    }
};

class Filterbank {
public:
    Filterbank();

    void synthesize(const ChannelData &ch, ChannelState &state, float *output);
    void drain(ChannelState &state, float *output) const;

private:
    Imdct long_imdct_;
    Imdct short_imdct_;
    std::array<std::array<float, frame_length>, 2> long_window_{};
    std::array<std::array<float, short_length>, 2> short_window_{};
    std::array<float, 2 * frame_length> buffer_{};
    std::array<float, 2 * short_length> short_buffer_{};
};

}
