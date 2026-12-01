#include "libnxfilter/nxfilter.hpp"
#include "libnxresample/nxresample.hpp"
#include "libnxscale/nxscale.hpp"
#include "libnxutil/error.hpp"

#include <cstdlib>

namespace nx {

namespace {

class PassThrough final : public FilterImpl {
public:
    int filter_frame(FilterContext &ctx, Frame &frame) override { return ctx.forward(frame); }
};

class Sink final : public FilterImpl {
public:
    int filter_frame(FilterContext &ctx, Frame &frame) override {
        ctx.queue.push_back(std::move(frame));
        return 0;
    }
};

PixelFormat parse_pix_fmt(const std::string &name) {
    for (int i = 0; i <= static_cast<int>(PixelFormat::YUV420P10LE); ++i) {
        if (get_pix_fmt_name(static_cast<PixelFormat>(i)) == name) {
            return static_cast<PixelFormat>(i);
        }
    }
    return PixelFormat::NONE;
}

SampleFormat parse_sample_fmt(const std::string &name) {
    for (int i = 0; i <= static_cast<int>(SampleFormat::DBLP); ++i) {
        if (get_sample_fmt_name(static_cast<SampleFormat>(i)) == name) {
            return static_cast<SampleFormat>(i);
        }
    }
    return SampleFormat::NONE;
}

class ScaleFilter final : public FilterImpl {
public:
    int init(FilterContext &, const std::string &args) override {
        width_ = std::atoi(filter_option(args, "w", 0).c_str());
        height_ = std::atoi(filter_option(args, "h", 1).c_str());
        const std::string fmt = filter_option(args, "format", 2);
        format_ = fmt.empty() ? PixelFormat::BGRA : parse_pix_fmt(fmt);
        flags_ = filter_option(args, "flags", 3) == "point" ? SCALE_POINT : SCALE_BILINEAR;
        return format_ == PixelFormat::NONE ? ERROR_EINVAL : 0;
    }

    int filter_frame(FilterContext &ctx, Frame &frame) override {
        const int w = width_ > 0 ? width_ : frame.width;
        const int h = height_ > 0 ? height_ : frame.height;
        const auto src = static_cast<PixelFormat>(frame.format);
        if (!scaler_ || frame.width != srcW_ || frame.height != srcH_ || src != srcFormat_) {
            scaler_ = ScaleContext::get_context(frame.width, frame.height, src, w, h, format_, flags_);
            srcW_ = frame.width;
            srcH_ = frame.height;
            srcFormat_ = src;
        }
        if (!scaler_) {
            return ERROR_PATCHWELCOME;
        }
        Frame out;
        const int ret = scaler_->scale_frame(out, frame);
        if (ret < 0) {
            return ret;
        }
        return ctx.forward(out);
    }

private:
    int width_ = 0;
    int height_ = 0;
    PixelFormat format_ = PixelFormat::BGRA;
    int flags_ = SCALE_BILINEAR;
    int srcW_ = 0;
    int srcH_ = 0;
    PixelFormat srcFormat_ = PixelFormat::NONE;
    std::unique_ptr<ScaleContext> scaler_;
};

class AresampleFilter final : public FilterImpl {
public:
    int init(FilterContext &, const std::string &args) override {
        rate_ = std::atoi(filter_option(args, "rate", 0).c_str());
        channels_ = std::atoi(filter_option(args, "channels", 1).c_str());
        const std::string fmt = filter_option(args, "format", 2);
        format_ = fmt.empty() ? SampleFormat::FLT : parse_sample_fmt(fmt);
        return format_ == SampleFormat::NONE ? ERROR_EINVAL : 0;
    }

    int filter_frame(FilterContext &ctx, Frame &frame) override {
        const auto inFmt = static_cast<SampleFormat>(frame.format);
        if (!resampler_ || inFmt != inFmt_ || frame.sample_rate != inRate_ || !(frame.ch_layout == inLayout_)) {
            const int rate = rate_ > 0 ? rate_ : frame.sample_rate;
            const ChannelLayout out = channel_layout_default(channels_ > 0 ? channels_ : frame.ch_layout.nb_channels);
            resampler_ = ResampleContext::alloc_set_opts2(out, format_, rate, frame.ch_layout, inFmt, frame.sample_rate);
            if (!resampler_ || resampler_->init() < 0) {
                resampler_.reset();
                return ERROR_EINVAL;
            }
            inFmt_ = inFmt;
            inRate_ = frame.sample_rate;
            inLayout_ = frame.ch_layout;
        }
        Frame out;
        const int ret = resampler_->convert_frame(out, &frame);
        if (ret <= 0) {
            return ret;
        }
        out.pts = frame.pts;
        return ctx.forward(out);
    }

private:
    int rate_ = 0;
    int channels_ = 0;
    SampleFormat format_ = SampleFormat::FLT;
    SampleFormat inFmt_ = SampleFormat::NONE;
    int inRate_ = 0;
    ChannelLayout inLayout_;
    std::unique_ptr<ResampleContext> resampler_;
};

template <typename T>
Filter make(const char *name, const char *description, MediaType type, int flags) {
    return Filter{name, description, type, flags, [] { return std::make_unique<T>(); }};
}

const FilterRegistrar buffer{make<PassThrough>("buffer", "Buffer video frames into the graph", MediaType::VIDEO, FILTER_FLAG_SOURCE)};
const FilterRegistrar abuffer{make<PassThrough>("abuffer", "Buffer audio frames into the graph", MediaType::AUDIO, FILTER_FLAG_SOURCE)};
const FilterRegistrar buffersink{make<Sink>("buffersink", "Buffer video frames out of the graph", MediaType::VIDEO, FILTER_FLAG_SINK)};
const FilterRegistrar abuffersink{make<Sink>("abuffersink", "Buffer audio frames out of the graph", MediaType::AUDIO, FILTER_FLAG_SINK)};
const FilterRegistrar null{make<PassThrough>("null", "Pass the video source unchanged", MediaType::VIDEO, 0)};
const FilterRegistrar anull{make<PassThrough>("anull", "Pass the audio source unchanged", MediaType::AUDIO, 0)};
const FilterRegistrar scale{make<ScaleFilter>("scale", "Scale the input video size and convert the pixel format", MediaType::VIDEO, 0)};
const FilterRegistrar aresample{make<AresampleFilter>("aresample", "Resample audio and convert the sample format and layout", MediaType::AUDIO, 0)};

}

}
