#include "libnxcodec/codec_internal.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <numbers>

namespace nx {

namespace {

constexpr int kCountSize = 4;
constexpr int kMaxBands = 25;
constexpr int kBandBits = 8;
constexpr int kFloatBits = 29;
constexpr int kMaxQuantiser = 95;
constexpr double kQuantiserStep = 0.0664;
constexpr int kCriticalFrequencies[kMaxBands] = {100,  200,  300,  400,  510,  630,  770,  920,  1080,
                                                 1270, 1480, 1720, 2000, 2320, 2700, 3150, 3700, 4400,
                                                 5300, 6400, 7700, 9500, 12000, 15500, 24500};
constexpr int kRunGroups[16] = {2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15, 16, 32, 64};

class BitReader {
public:
    BitReader(const std::uint8_t *data, std::size_t size) : data_(data), bits_(size * 8) {}

    std::uint32_t get(int count) {
        std::uint64_t value = 0;
        const std::size_t first = pos_ >> 3;
        const std::size_t last = std::min(first + 5, bits_ >> 3);
        for (std::size_t i = first; i < last; ++i) {
            value |= static_cast<std::uint64_t>(data_[i]) << (8 * (i - first));
        }
        value >>= pos_ & 7;
        pos_ += static_cast<std::size_t>(count);
        return static_cast<std::uint32_t>(value & ((std::uint64_t{1} << count) - 1));
    }

    float get_float() {
        const int exponent = static_cast<int>(get(5));
        const float value = std::ldexp(static_cast<float>(get(23)), exponent - 23);
        return get(1) ? -value : value;
    }

    void align() { pos_ = (pos_ + 31) & ~std::size_t{31}; }
    std::size_t left() const { return pos_ < bits_ ? bits_ - pos_ : 0; }
    bool overrun() const { return pos_ > bits_; }

private:
    const std::uint8_t *data_;
    std::size_t bits_;
    std::size_t pos_ = 0;
};

class Fft {
public:
    void init(int size) {
        size_ = size;
        twiddles_.resize(static_cast<std::size_t>(size / 2));
        for (int i = 0; i < size / 2; ++i) {
            const double angle = -2.0 * std::numbers::pi * i / size;
            twiddles_[static_cast<std::size_t>(i)] = {static_cast<float>(std::cos(angle)),
                                                      static_cast<float>(std::sin(angle))};
        }
    }

    void transform(std::vector<std::complex<float>> &data) const {
        for (int i = 1, j = 0; i < size_; ++i) {
            int bit = size_ >> 1;
            for (; j & bit; bit >>= 1) {
                j ^= bit;
            }
            j ^= bit;
            if (i < j) {
                std::swap(data[static_cast<std::size_t>(i)], data[static_cast<std::size_t>(j)]);
            }
        }
        for (int half = 1; half < size_; half *= 2) {
            const int step = size_ / (2 * half);
            for (int start = 0; start < size_; start += 2 * half) {
                for (int i = 0; i < half; ++i) {
                    const std::complex<float> w = twiddles_[static_cast<std::size_t>(i * step)];
                    std::complex<float> &a = data[static_cast<std::size_t>(start + i)];
                    std::complex<float> &b = data[static_cast<std::size_t>(start + i + half)];
                    const std::complex<float> t{b.real() * w.real() - b.imag() * w.imag(),
                                                b.real() * w.imag() + b.imag() * w.real()};
                    b = a - t;
                    a += t;
                }
            }
        }
    }

private:
    int size_ = 0;
    std::vector<std::complex<float>> twiddles_;
};

class BinkAudioDecoder final : public CodecImpl {
public:
    int init(CodecContext &avctx) override {
        channels_ = avctx.ch_layout.nb_channels;
        if (avctx.sample_rate <= 0 || avctx.sample_rate > 0xffff || channels_ < 1 || channels_ > 2) {
            return ERROR_INVALIDDATA;
        }
        dct_ = avctx.codec_id == CodecID::BINKAUDIO_DCT;
        int rate = avctx.sample_rate;
        length_ = rate < 22050 ? 512 : rate < 44100 ? 1024 : 2048;
        transforms_ = channels_;
        if (!dct_) {
            rate *= channels_;
            length_ *= channels_;
            transforms_ = 1;
        }
        overlap_ = length_ / 16;
        const int half_rate = (rate + 1) / 2;
        bands_.assign(1, 2);
        while (bands_.size() < kMaxBands && kCriticalFrequencies[bands_.size() - 1] < half_rate) {
            bands_.push_back(2 * (kCriticalFrequencies[bands_.size() - 1] * (length_ / 2) / half_rate));
        }
        bands_.push_back(length_);

        const double scale = 2.0 / (std::sqrt(static_cast<double>(length_)) * 32768.0);
        rotation_.resize(static_cast<std::size_t>(length_));
        for (int i = 0; i < length_; ++i) {
            const double angle = dct_ ? -std::numbers::pi * i / (2.0 * length_) : 0.0;
            rotation_[static_cast<std::size_t>(i)] = {static_cast<float>(std::cos(angle) * scale),
                                                      static_cast<float>(std::sin(angle) * scale)};
        }
        fft_.init(length_);
        spectrum_.resize(static_cast<std::size_t>(length_));
        coefs_.resize(static_cast<std::size_t>(length_));
        for (int i = 0; i < transforms_; ++i) {
            output_[i].resize(static_cast<std::size_t>(length_));
            tail_[i].resize(static_cast<std::size_t>(overlap_));
        }
        avctx.sample_fmt = SampleFormat::FLTP;
        return 0;
    }

    int decode(CodecContext &avctx, Frame &frame, int &got_frame, const Packet &pkt) override {
        got_frame = 0;
        if (pkt.size() <= kCountSize) {
            return ERROR_INVALIDDATA;
        }
        const std::uint8_t *data = pkt.data.data();
        const std::uint32_t bytes = static_cast<std::uint32_t>(data[0]) | static_cast<std::uint32_t>(data[1]) << 8 |
                                    static_cast<std::uint32_t>(data[2]) << 16 | static_cast<std::uint32_t>(data[3]) << 24;
        BitReader bits(data + kCountSize, pkt.data.size() - kCountSize);
        const int block_samples = (length_ - overlap_) * transforms_ / channels_;
        const std::size_t block_bits = static_cast<std::size_t>(transforms_) *
                                       (2 * kFloatBits + (bands_.size() - 1) * kBandBits);
        const std::size_t samples = bytes / static_cast<std::size_t>(channels_ * 2);
        const std::size_t step = static_cast<std::size_t>(block_samples);
        const std::size_t blocks = std::min((samples + step - 1) / step, bits.left() / block_bits);
        if (blocks == 0) {
            return ERROR_INVALIDDATA;
        }
        frame.nb_samples = static_cast<int>(std::min(samples, blocks * step));
        frame.format = static_cast<int>(avctx.sample_fmt);
        frame.sample_rate = avctx.sample_rate;
        frame.ch_layout = avctx.ch_layout;
        const int ret = frame.get_buffer();
        if (ret < 0) {
            return ret;
        }
        int written = 0;
        for (std::size_t i = 0; i < blocks; ++i) {
            if (!decode_block(bits)) {
                break;
            }
            const int count = std::min(block_samples, frame.nb_samples - written);
            write_block(frame, written, count);
            written += count;
        }
        if (written == 0) {
            return ERROR_INVALIDDATA;
        }
        if (written < frame.nb_samples) {
            frame.nb_samples = written;
            for (int c = 0; c < channels_; ++c) {
                const std::size_t size = static_cast<std::size_t>(written) * sizeof(float);
                frame.data[static_cast<std::size_t>(c)].resize(size);
                frame.linesize[static_cast<std::size_t>(c)] = static_cast<int>(size);
            }
        }
        got_frame = 1;
        return pkt.size();
    }

    void flush(CodecContext &) override { first_ = true; }

private:
    bool read_coefficients(BitReader &bits) {
        coefs_[0] = bits.get_float();
        coefs_[1] = bits.get_float();
        float quantisers[kMaxBands];
        const std::size_t bands = bands_.size() - 1;
        for (std::size_t i = 0; i < bands; ++i) {
            const int index = std::min(static_cast<int>(bits.get(kBandBits)), kMaxQuantiser);
            quantisers[i] = static_cast<float>(std::pow(10.0, index * kQuantiserStep));
        }
        std::size_t band = 0;
        int i = 2;
        while (i < length_) {
            if (bits.overrun()) {
                return false;
            }
            const int groups = bits.get(1) ? kRunGroups[bits.get(4)] : 1;
            const int end = std::min(length_, i + groups * 8);
            const int width = static_cast<int>(bits.get(4));
            if (width == 0) {
                std::fill(coefs_.begin() + i, coefs_.begin() + end, 0.0f);
                i = end;
                continue;
            }
            for (; i < end; ++i) {
                while (band + 1 < bands && i >= bands_[band + 1]) {
                    ++band;
                }
                float value = 0.0f;
                if (const std::uint32_t level = bits.get(width)) {
                    value = static_cast<float>(level) * quantisers[band];
                    if (bits.get(1)) {
                        value = -value;
                    }
                }
                coefs_[static_cast<std::size_t>(i)] = value;
            }
        }
        return !bits.overrun();
    }

    void inverse_rdft(std::vector<float> &out) {
        const std::size_t n = coefs_.size();
        const float scale = rotation_[0].real();
        spectrum_[0] = coefs_[0] * 0.5f * scale;
        spectrum_[n / 2] = coefs_[1] * 0.5f * scale;
        for (std::size_t i = 1; i < n / 2; ++i) {
            spectrum_[i] = {coefs_[2 * i] * scale, coefs_[2 * i + 1] * scale};
            spectrum_[n - i] = 0.0f;
        }
        fft_.transform(spectrum_);
        for (std::size_t i = 0; i < n; ++i) {
            out[i] = spectrum_[i].real();
        }
    }

    void inverse_dct(std::vector<float> &out) {
        const std::size_t n = coefs_.size();
        for (std::size_t i = 0; i < n; ++i) {
            spectrum_[i] = {coefs_[i] * rotation_[i].real(), coefs_[i] * rotation_[i].imag()};
        }
        fft_.transform(spectrum_);
        for (std::size_t i = 0; i < n / 2; ++i) {
            out[2 * i] = spectrum_[i].real();
            out[2 * i + 1] = spectrum_[n - 1 - i].real();
        }
    }

    bool decode_block(BitReader &bits) {
        if (dct_) {
            bits.get(2);
        }
        for (int t = 0; t < transforms_; ++t) {
            if (!read_coefficients(bits)) {
                return false;
            }
            if (dct_) {
                inverse_dct(output_[t]);
            } else {
                inverse_rdft(output_[t]);
            }
        }
        bits.align();
        for (int t = 0; t < transforms_; ++t) {
            std::vector<float> &out = output_[t];
            std::vector<float> &tail = tail_[t];
            if (!first_) {
                for (int i = 0; i < overlap_; ++i) {
                    const std::size_t at = static_cast<std::size_t>(i);
                    out[at] = (tail[at] * static_cast<float>(overlap_ - i) + out[at] * static_cast<float>(i)) /
                              static_cast<float>(overlap_);
                }
            }
            std::copy(out.end() - overlap_, out.end(), tail.begin());
        }
        first_ = false;
        return true;
    }

    void write_block(Frame &frame, int written, int samples) {
        const int step = channels_ / transforms_;
        for (int c = 0; c < channels_; ++c) {
            const float *in = output_[transforms_ == 1 ? 0 : c].data() + (transforms_ == 1 ? c : 0);
            std::uint8_t *out = frame.data[static_cast<std::size_t>(c)].data() + static_cast<std::size_t>(written) * sizeof(float);
            for (int i = 0; i < samples; ++i) {
                const float value = std::clamp(in[i * step], -1.0f, 1.0f);
                std::memcpy(out + static_cast<std::size_t>(i) * sizeof(float), &value, sizeof value);
            }
        }
    }

    int channels_ = 0;
    int transforms_ = 0;
    int length_ = 0;
    int overlap_ = 0;
    bool dct_ = false;
    bool first_ = true;
    std::vector<int> bands_;
    std::vector<std::complex<float>> rotation_;
    std::vector<std::complex<float>> spectrum_;
    std::vector<float> coefs_;
    std::vector<float> output_[2];
    std::vector<float> tail_[2];
    Fft fft_;
};

const CodecRegistrar rdft_registrar{Codec{"binkaudio_rdft", "Bink Audio (RDFT)", MediaType::AUDIO, CodecID::BINKAUDIO_RDFT,
                                          CODEC_CAP_DR1, [] { return std::make_unique<BinkAudioDecoder>(); }}};
const CodecRegistrar dct_registrar{Codec{"binkaudio_dct", "Bink Audio (DCT)", MediaType::AUDIO, CodecID::BINKAUDIO_DCT,
                                         CODEC_CAP_DR1, [] { return std::make_unique<BinkAudioDecoder>(); }}};

}

}
