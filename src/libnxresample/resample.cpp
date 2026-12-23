#include "libnxresample/nxresample.hpp"
#include "libnxutil/error.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace nx {

std::unique_ptr<ResampleContext> ResampleContext::alloc_set_opts2(const ChannelLayout &out_ch_layout, SampleFormat out_sample_fmt,
                                                                  int out_sample_rate, const ChannelLayout &in_ch_layout,
                                                                  SampleFormat in_sample_fmt, int in_sample_rate) {
    std::unique_ptr<ResampleContext> s(new ResampleContext());
    s->out_layout_ = out_ch_layout;
    s->out_fmt_ = out_sample_fmt;
    s->out_rate_ = out_sample_rate;
    s->in_layout_ = in_ch_layout;
    s->in_fmt_ = in_sample_fmt;
    s->in_rate_ = in_sample_rate;
    return s;
}

namespace {

double bessel_i0(double x) {
    double sum = 1.0;
    double term = 1.0;
    const double half = x / 2.0;
    for (int k = 1; k < 64; ++k) {
        term *= (half / k) * (half / k);
        sum += term;
        if (term < sum * 1e-17) {
            break;
        }
    }
    return sum;
}

constexpr double kaiser_beta = 10.0;
constexpr int sinc_phases = 1024;

}

int ResampleContext::set_filter(ResampleFilter filter, int half_length, double cutoff) {
    if (half_length < 2 || half_length > 256 || !(cutoff > 0.0 && cutoff <= 1.0)) {
        return ERROR_EINVAL;
    }
    filter_ = filter;
    half_length_ = half_length;
    cutoff_ = cutoff;
    return 0;
}

void ResampleContext::build_kernel() {
    const int taps = 2 * half_length_;
    phases_ = sinc_phases;
    const double fc = cutoff_ * std::min(1.0, static_cast<double>(out_rate_) / in_rate_);
    const double pi = 3.14159265358979323846;
    const double norm = bessel_i0(kaiser_beta);
    kernel_.assign(static_cast<std::size_t>(phases_ + 1) * static_cast<std::size_t>(taps), 0.0f);
    std::vector<double> row(static_cast<std::size_t>(taps));
    for (int p = 0; p <= phases_; ++p) {
        const double fraction = static_cast<double>(p) / phases_;
        double sum = 0.0;
        for (int k = 0; k < taps; ++k) {
            const double u = static_cast<double>(k - (half_length_ - 1)) - fraction;
            const double x = u / half_length_;
            double w = 0.0;
            if (std::abs(x) < 1.0) {
                w = bessel_i0(kaiser_beta * std::sqrt(1.0 - x * x)) / norm;
            }
            const double a = pi * fc * u;
            const double sinc = std::abs(a) < 1e-12 ? 1.0 : std::sin(a) / a;
            row[static_cast<std::size_t>(k)] = fc * sinc * w;
            sum += row[static_cast<std::size_t>(k)];
        }
        for (int k = 0; k < taps; ++k) {
            kernel_[static_cast<std::size_t>(p) * static_cast<std::size_t>(taps) + static_cast<std::size_t>(k)] =
                static_cast<float>(row[static_cast<std::size_t>(k)] / sum);
        }
    }
}

float ResampleContext::sinc_sample(const std::vector<float> &h, std::size_t i0, double fraction) const {
    const int taps = 2 * half_length_;
    const double scaled = fraction * phases_;
    const int p = std::min(static_cast<int>(scaled), phases_ - 1);
    const float a = static_cast<float>(scaled - p);
    const float *r0 = kernel_.data() + static_cast<std::size_t>(p) * static_cast<std::size_t>(taps);
    const float *r1 = r0 + taps;
    const float *x = h.data() + (i0 - static_cast<std::size_t>(half_length_ - 1));
    float acc0 = 0.0f;
    float acc1 = 0.0f;
    for (int k = 0; k < taps; ++k) {
        acc0 += r0[k] * x[k];
        acc1 += r1[k] * x[k];
    }
    return acc0 + (acc1 - acc0) * a;
}

int ResampleContext::init() {
    if (out_rate_ <= 0 || in_rate_ <= 0 || out_layout_.nb_channels <= 0 || in_layout_.nb_channels <= 0) {
        return ERROR_EINVAL;
    }
    if (out_fmt_ != SampleFormat::FLT && out_fmt_ != SampleFormat::FLTP && out_fmt_ != SampleFormat::S16 &&
        out_fmt_ != SampleFormat::S16P) {
        return ERROR_PATCHWELCOME;
    }
    history_.assign(static_cast<std::size_t>(out_layout_.nb_channels), {});
    position_ = 0.0;
    flushed_ = false;
    if (filter_ == ResampleFilter::SINC) {
        build_kernel();
        for (auto &h : history_) {
            h.assign(static_cast<std::size_t>(half_length_), 0.0f);
        }
        position_ = static_cast<double>(half_length_);
    }
    initialized_ = true;
    return 0;
}

void ResampleContext::close() {
    initialized_ = false;
    history_.clear();
}

float ResampleContext::read_sample(const Frame &f, int channel, int index) const {
    const auto fmt = static_cast<SampleFormat>(f.format);
    const int bytes = get_bytes_per_sample(fmt);
    const int channels = f.ch_layout.nb_channels;
    const std::uint8_t *p = sample_fmt_is_planar(fmt)
                                ? f.data[static_cast<std::size_t>(channel)].data() + static_cast<std::size_t>(index) * bytes
                                : f.data[0].data() + (static_cast<std::size_t>(index) * channels + channel) * bytes;
    switch (fmt) {
    case SampleFormat::U8:
    case SampleFormat::U8P:
        return (static_cast<float>(p[0]) - 128.0f) / 128.0f;
    case SampleFormat::S16:
    case SampleFormat::S16P: {
        std::int16_t v = 0;
        std::memcpy(&v, p, 2);
        return static_cast<float>(v) / 32768.0f;
    }
    case SampleFormat::S32:
    case SampleFormat::S32P: {
        std::int32_t v = 0;
        std::memcpy(&v, p, 4);
        return static_cast<float>(static_cast<double>(v) / 2147483648.0);
    }
    case SampleFormat::FLT:
    case SampleFormat::FLTP: {
        float v = 0;
        std::memcpy(&v, p, 4);
        return v;
    }
    case SampleFormat::DBL:
    case SampleFormat::DBLP: {
        double v = 0;
        std::memcpy(&v, p, 8);
        return static_cast<float>(v);
    }
    case SampleFormat::NONE:
        break;
    }
    return 0.0f;
}

void ResampleContext::mix(const Frame &in, std::vector<float> &planar) const {
    const int inCh = in.ch_layout.nb_channels;
    const int outCh = out_layout_.nb_channels;
    const int n = in.nb_samples;
    planar.assign(static_cast<std::size_t>(n) * outCh, 0.0f);
    for (int i = 0; i < n; ++i) {
        for (int o = 0; o < outCh; ++o) {
            float v = 0.0f;
            if (inCh == outCh) {
                v = read_sample(in, o, i);
            } else if (inCh == 1) {
                v = read_sample(in, 0, i);
            } else if (outCh == 1) {
                for (int c = 0; c < inCh; ++c) {
                    v += read_sample(in, c, i);
                }
                v /= static_cast<float>(inCh);
            } else if (outCh == 2) {
                const float l = read_sample(in, 0, i);
                const float r = read_sample(in, 1, i);
                const float centre = inCh > 2 ? read_sample(in, 2, i) : 0.0f;
                const float sl = inCh > 4 ? read_sample(in, inCh >= 6 ? 4 : 3, i) : 0.0f;
                const float sr = inCh > 5 ? read_sample(in, 5, i) : 0.0f;
                v = o == 0 ? l + 0.707f * centre + 0.707f * sl : r + 0.707f * centre + 0.707f * sr;
                if (inCh > 2) {
                    v *= 0.5f;
                }
            } else {
                v = o < inCh ? read_sample(in, o, i) : 0.0f;
            }
            planar[static_cast<std::size_t>(o) * n + i] = v;
        }
    }
}

int ResampleContext::convert_frame(Frame &out, const Frame *in) {
    if (!initialized_) {
        return ERROR_EINVAL;
    }
    const int outCh = out_layout_.nb_channels;
    std::vector<float> planar;
    int n = 0;
    if (in != nullptr && in->nb_samples > 0) {
        mix(*in, planar);
        n = in->nb_samples;
    }
    for (int c = 0; c < outCh; ++c) {
        auto &h = history_[static_cast<std::size_t>(c)];
        h.insert(h.end(), planar.begin() + static_cast<std::ptrdiff_t>(c) * n, planar.begin() + static_cast<std::ptrdiff_t>(c + 1) * n);
    }
    const double step = static_cast<double>(in_rate_) / out_rate_;
    std::vector<std::vector<float>> result(static_cast<std::size_t>(outCh));
    if (filter_ == ResampleFilter::SINC) {
        if (in == nullptr && !flushed_) {
            for (auto &h : history_) {
                h.insert(h.end(), static_cast<std::size_t>(half_length_), 0.0f);
            }
            flushed_ = true;
        } else if (in != nullptr) {
            flushed_ = false;
        }
        const std::size_t available = history_.empty() ? 0 : history_[0].size();
        const auto reach = static_cast<std::size_t>(half_length_);
        while (static_cast<std::size_t>(position_) + reach < available) {
            const auto i0 = static_cast<std::size_t>(position_);
            const double fraction = position_ - static_cast<double>(i0);
            for (int c = 0; c < outCh; ++c) {
                result[static_cast<std::size_t>(c)].push_back(sinc_sample(history_[static_cast<std::size_t>(c)], i0, fraction));
            }
            position_ += step;
        }
        const auto floor_position = static_cast<std::size_t>(position_);
        const std::size_t keep_from = floor_position >= reach - 1 ? floor_position - (reach - 1) : 0;
        const std::size_t consumed = std::min(available, keep_from);
        for (auto &h : history_) {
            h.erase(h.begin(), h.begin() + static_cast<std::ptrdiff_t>(consumed));
        }
        position_ -= static_cast<double>(consumed);
    } else {
        const std::size_t available = history_.empty() ? 0 : history_[0].size();
        while (position_ + 1.0 < static_cast<double>(available) || (in == nullptr && position_ < static_cast<double>(available))) {
            const std::size_t i0 = static_cast<std::size_t>(position_);
            const std::size_t i1 = std::min(i0 + 1, available - 1);
            const float t = static_cast<float>(position_ - static_cast<double>(i0));
            for (int c = 0; c < outCh; ++c) {
                const auto &h = history_[static_cast<std::size_t>(c)];
                result[static_cast<std::size_t>(c)].push_back(h[i0] * (1.0f - t) + h[i1] * t);
            }
            position_ += step;
        }
        const std::size_t consumed = std::min(available, static_cast<std::size_t>(position_));
        for (auto &h : history_) {
            h.erase(h.begin(), h.begin() + static_cast<std::ptrdiff_t>(consumed));
        }
        position_ -= static_cast<double>(consumed);
    }

    const int produced = result.empty() ? 0 : static_cast<int>(result[0].size());
    out.unref();
    out.nb_samples = produced;
    out.format = static_cast<int>(out_fmt_);
    out.sample_rate = out_rate_;
    out.ch_layout = out_layout_;
    if (produced == 0) {
        return 0;
    }
    const int ret = out.get_buffer();
    if (ret < 0) {
        return ret;
    }
    const bool planarOut = sample_fmt_is_planar(out_fmt_);
    const bool s16 = out_fmt_ == SampleFormat::S16 || out_fmt_ == SampleFormat::S16P;
    for (int c = 0; c < outCh; ++c) {
        for (int i = 0; i < produced; ++i) {
            const float v = std::clamp(result[static_cast<std::size_t>(c)][static_cast<std::size_t>(i)], -1.0f, 1.0f);
            const std::size_t index = planarOut ? static_cast<std::size_t>(i) : static_cast<std::size_t>(i) * outCh + c;
            std::uint8_t *plane = out.data[planarOut ? static_cast<std::size_t>(c) : 0].data();
            if (s16) {
                const std::int16_t s = static_cast<std::int16_t>(std::lrint(v * 32767.0f));
                std::memcpy(plane + index * 2, &s, 2);
            } else {
                std::memcpy(plane + index * 4, &v, 4);
            }
        }
    }
    return produced;
}

}
