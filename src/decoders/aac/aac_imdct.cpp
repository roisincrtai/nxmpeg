#include "decoders/aac/aac_imdct.hpp"

#include <cmath>
#include <numbers>
#include <utility>

namespace nx::aac {

Imdct::Imdct(int output_length, double scale) : n_(output_length), m_(output_length / 2), l_(output_length / 4) {
    const double pi = std::numbers::pi;
    int log2l = 0;
    while ((1 << log2l) < l_) {
        ++log2l;
    }
    bitrev_.resize(static_cast<std::size_t>(l_));
    for (int i = 0; i < l_; ++i) {
        int r = 0;
        for (int b = 0; b < log2l; ++b) {
            if (i & (1 << b)) {
                r |= 1 << (log2l - 1 - b);
            }
        }
        bitrev_[static_cast<std::size_t>(i)] = r;
    }
    fft_cos_.resize(static_cast<std::size_t>(l_ / 2));
    fft_sin_.resize(static_cast<std::size_t>(l_ / 2));
    for (int k = 0; k < l_ / 2; ++k) {
        const double a = -2.0 * pi * k / l_;
        fft_cos_[static_cast<std::size_t>(k)] = static_cast<float>(std::cos(a));
        fft_sin_[static_cast<std::size_t>(k)] = static_cast<float>(std::sin(a));
    }
    pre_cos_.resize(static_cast<std::size_t>(l_));
    pre_sin_.resize(static_cast<std::size_t>(l_));
    post_cos_.resize(static_cast<std::size_t>(l_));
    post_sin_.resize(static_cast<std::size_t>(l_));
    for (int k = 0; k < l_; ++k) {
        const double a = -pi * (k + 0.125) / m_;
        pre_cos_[static_cast<std::size_t>(k)] = static_cast<float>(std::cos(a));
        pre_sin_[static_cast<std::size_t>(k)] = static_cast<float>(std::sin(a));
        post_cos_[static_cast<std::size_t>(k)] = static_cast<float>(std::cos(a) * scale);
        post_sin_[static_cast<std::size_t>(k)] = static_cast<float>(std::sin(a) * scale);
    }
    re_.resize(static_cast<std::size_t>(l_));
    im_.resize(static_cast<std::size_t>(l_));
    u_.resize(static_cast<std::size_t>(m_));
}

void Imdct::fft() {
    float *re = re_.data();
    float *im = im_.data();
    for (int i = 0; i < l_; ++i) {
        const int j = bitrev_[static_cast<std::size_t>(i)];
        if (j > i) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (int size = 2; size <= l_; size <<= 1) {
        const int half = size >> 1;
        const int step = l_ / size;
        for (int start = 0; start < l_; start += size) {
            for (int j = 0; j < half; ++j) {
                const float wr = fft_cos_[static_cast<std::size_t>(j * step)];
                const float wi = fft_sin_[static_cast<std::size_t>(j * step)];
                const int a = start + j;
                const int b = a + half;
                const float tr = re[b] * wr - im[b] * wi;
                const float ti = re[b] * wi + im[b] * wr;
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
            }
        }
    }
}

void Imdct::transform(const float *coefs, float *output) {
    float *re = re_.data();
    float *im = im_.data();
    for (int k = 0; k < l_; ++k) {
        const float xr = coefs[2 * k];
        const float xi = coefs[m_ - 1 - 2 * k];
        const float c = pre_cos_[static_cast<std::size_t>(k)];
        const float s = pre_sin_[static_cast<std::size_t>(k)];
        re[k] = xr * c - xi * s;
        im[k] = xr * s + xi * c;
    }
    fft();
    float *u = u_.data();
    for (int j = 0; j < l_; ++j) {
        const float c = post_cos_[static_cast<std::size_t>(j)];
        const float s = post_sin_[static_cast<std::size_t>(j)];
        const float wr = re[j] * c - im[j] * s;
        const float wi = re[j] * s + im[j] * c;
        u[2 * j] = wr;
        u[m_ - 1 - 2 * j] = -wi;
    }
    const int half = m_ / 2;
    for (int n = 0; n < half; ++n) {
        output[n] = u[n + half];
    }
    for (int n = half; n < 3 * half; ++n) {
        output[n] = -u[3 * half - 1 - n];
    }
    for (int n = 3 * half; n < n_; ++n) {
        output[n] = -u[n - 3 * half];
    }
}

}
