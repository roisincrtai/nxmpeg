#include "decoders/aac/aac_filterbank.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

namespace nx::aac {

namespace {

double bessel_i0(double x) {
    const double half = x / 2.0;
    double term = 1.0;
    double sum = 1.0;
    for (int k = 1; k < 100; ++k) {
        term *= half / k;
        const double sq = term * term;
        sum += sq;
        if (sq < sum * 1e-17) {
            break;
        }
    }
    return sum;
}

template <std::size_t Half>
void make_sine_window(std::array<float, Half> &window) {
    const double n = 2.0 * Half;
    for (std::size_t i = 0; i < Half; ++i) {
        window[i] = static_cast<float>(std::sin(std::numbers::pi / n * (static_cast<double>(i) + 0.5)));
    }
}

template <std::size_t Half>
void make_kbd_window(std::array<float, Half> &window, double alpha) {
    const double n = 2.0 * Half;
    const double quarter = n / 4.0;
    std::vector<double> kaiser(Half + 1);
    for (std::size_t i = 0; i <= Half; ++i) {
        const double r = (static_cast<double>(i) - quarter) / quarter;
        kaiser[i] = bessel_i0(std::numbers::pi * alpha * std::sqrt(std::max(0.0, 1.0 - r * r)));
    }
    double total = 0.0;
    for (double v : kaiser) {
        total += v;
    }
    double running = 0.0;
    for (std::size_t i = 0; i < Half; ++i) {
        running += kaiser[i];
        window[i] = static_cast<float>(std::sqrt(running / total));
    }
}

constexpr int long_start_flat = 448;

}

Filterbank::Filterbank()
    : long_imdct_(2 * frame_length, 1.0 / (frame_length * 32768.0)),
      short_imdct_(2 * short_length, 1.0 / (short_length * 32768.0)) {
    make_sine_window(long_window_[0]);
    make_kbd_window(long_window_[1], 4.0);
    make_sine_window(short_window_[0]);
    make_kbd_window(short_window_[1], 6.0);
}

void Filterbank::synthesize(const ChannelData &ch, ChannelState &state, float *output) {
    const int sequence = ch.ics.window_sequence;
    const int shape = ch.ics.window_shape;
    const int prev = state.previous_shape;
    float *buf = buffer_.data();
    const float *long_prev = long_window_[static_cast<std::size_t>(prev)].data();
    const float *long_cur = long_window_[static_cast<std::size_t>(shape)].data();
    const float *short_prev = short_window_[static_cast<std::size_t>(prev)].data();
    const float *short_cur = short_window_[static_cast<std::size_t>(shape)].data();

    if (sequence == EIGHT_SHORT_SEQUENCE) {
        buffer_.fill(0.0f);
        float *tmp = short_buffer_.data();
        for (int w = 0; w < 8; ++w) {
            short_imdct_.transform(ch.coef.data() + w * short_length, tmp);
            const float *rise = w == 0 ? short_prev : short_cur;
            float *dst = buf + long_start_flat + w * short_length;
            for (int n = 0; n < short_length; ++n) {
                dst[n] += tmp[n] * rise[n];
                dst[short_length + n] += tmp[short_length + n] * short_cur[short_length - 1 - n];
            }
        }
    } else {
        long_imdct_.transform(ch.coef.data(), buf);
        if (sequence == LONG_STOP_SEQUENCE) {
            for (int n = 0; n < long_start_flat; ++n) {
                buf[n] = 0.0f;
            }
            for (int n = 0; n < short_length; ++n) {
                buf[long_start_flat + n] *= short_prev[n];
            }
        } else {
            for (int n = 0; n < frame_length; ++n) {
                buf[n] *= long_prev[n];
            }
        }
        float *right = buf + frame_length;
        if (sequence == LONG_START_SEQUENCE) {
            for (int n = 0; n < short_length; ++n) {
                right[long_start_flat + n] *= short_cur[short_length - 1 - n];
            }
            for (int n = long_start_flat + short_length; n < frame_length; ++n) {
                right[n] = 0.0f;
            }
        } else {
            for (int n = 0; n < frame_length; ++n) {
                right[n] *= long_cur[frame_length - 1 - n];
            }
        }
    }

    float *overlap = state.overlap.data();
    for (int n = 0; n < frame_length; ++n) {
        output[n] = buf[n] + overlap[n];
        overlap[n] = buf[frame_length + n];
    }
    state.previous_shape = shape;
}

void Filterbank::drain(ChannelState &state, float *output) const {
    std::copy(state.overlap.begin(), state.overlap.end(), output);
    state.overlap.fill(0.0f);
}

}
