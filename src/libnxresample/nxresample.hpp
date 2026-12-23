#pragma once

#include "libnxutil/channel_layout.hpp"
#include "libnxutil/frame.hpp"
#include "libnxutil/samplefmt.hpp"

#include <memory>
#include <vector>

namespace nx {

enum class ResampleFilter { LINEAR, SINC };

class ResampleContext {
public:
    static std::unique_ptr<ResampleContext> alloc_set_opts2(const ChannelLayout &out_ch_layout, SampleFormat out_sample_fmt,
                                                            int out_sample_rate, const ChannelLayout &in_ch_layout,
                                                            SampleFormat in_sample_fmt, int in_sample_rate);
    int set_filter(ResampleFilter filter, int half_length = 32, double cutoff = 0.9);
    int init();
    int convert_frame(Frame &output, const Frame *input);
    void close();

private:
    ResampleContext() = default;

    float read_sample(const Frame &frame, int channel, int index) const;
    void mix(const Frame &input, std::vector<float> &planar) const;
    void build_kernel();
    float sinc_sample(const std::vector<float> &history, std::size_t index, double fraction) const;

    ChannelLayout out_layout_;
    SampleFormat out_fmt_ = SampleFormat::NONE;
    int out_rate_ = 0;
    ChannelLayout in_layout_;
    SampleFormat in_fmt_ = SampleFormat::NONE;
    int in_rate_ = 0;
    double position_ = 0.0;
    std::vector<std::vector<float>> history_;
    bool initialized_ = false;
    ResampleFilter filter_ = ResampleFilter::LINEAR;
    int half_length_ = 32;
    double cutoff_ = 0.9;
    int phases_ = 0;
    std::vector<float> kernel_;
    bool flushed_ = false;
};

}
