#pragma once

#include "libnxutil/channel_layout.hpp"
#include "libnxutil/frame.hpp"
#include "libnxutil/samplefmt.hpp"

#include <memory>
#include <vector>

namespace nx {

class ResampleContext {
public:
    static std::unique_ptr<ResampleContext> alloc_set_opts2(const ChannelLayout &out_ch_layout, SampleFormat out_sample_fmt,
                                                            int out_sample_rate, const ChannelLayout &in_ch_layout,
                                                            SampleFormat in_sample_fmt, int in_sample_rate);
    int init();
    int convert_frame(Frame &output, const Frame *input);
    void close();

private:
    ResampleContext() = default;

    float read_sample(const Frame &frame, int channel, int index) const;
    void mix(const Frame &input, std::vector<float> &planar) const;

    ChannelLayout out_layout_;
    SampleFormat out_fmt_ = SampleFormat::NONE;
    int out_rate_ = 0;
    ChannelLayout in_layout_;
    SampleFormat in_fmt_ = SampleFormat::NONE;
    int in_rate_ = 0;
    double position_ = 0.0;
    std::vector<std::vector<float>> history_;
    bool initialized_ = false;
};

}
