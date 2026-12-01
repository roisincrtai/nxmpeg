#include "decoders/aac/aac_channel.hpp"

#include "decoders/aac/aac_huffman.hpp"
#include "libnxutil/error.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace nx::aac {

namespace {

struct PulseData {
    int count = 0;
    std::array<int, 4> position{};
    std::array<int, 4> amplitude{};
};

constexpr int max_tns_order_long = 12;
constexpr int max_tns_order_short = 7;

int first_window_of_group(const IcsInfo &ics, int group) {
    int w = 0;
    for (int g = 0; g < group; ++g) {
        w += ics.group_length[static_cast<std::size_t>(g)];
    }
    return w;
}

int read_escape(BitReader &br, int &value) {
    int prefix = 0;
    while (br.read_bit()) {
        if (++prefix > 8) {
            return ERROR_INVALIDDATA;
        }
    }
    const int bits = prefix + 4;
    value = (1 << bits) + static_cast<int>(br.read(bits));
    return 0;
}

}

ChannelDecoder::ChannelDecoder() {
    for (std::size_t i = 0; i < pow43_.size(); ++i) {
        pow43_[i] = static_cast<float>(std::pow(static_cast<double>(i), 4.0 / 3.0));
    }
    for (std::size_t i = 0; i < gain_.size(); ++i) {
        gain_[i] = static_cast<float>(std::exp2((static_cast<double>(i) - 100.0) / 4.0));
    }
}

int ChannelDecoder::parse_ics_info(BitReader &br, IcsInfo &ics) const {
    br.skip(1);
    ics.window_sequence = static_cast<int>(br.read(2));
    ics.window_shape = static_cast<int>(br.read(1));
    if (ics.window_sequence == EIGHT_SHORT_SEQUENCE) {
        ics.max_sfb = static_cast<int>(br.read(4));
        const std::uint32_t grouping = br.read(7);
        ics.num_windows = 8;
        ics.num_groups = 1;
        ics.group_length.fill(0);
        ics.group_length[0] = 1;
        for (int w = 1; w < 8; ++w) {
            if (grouping & (1u << (7 - w))) {
                ++ics.group_length[static_cast<std::size_t>(ics.num_groups - 1)];
            } else {
                ics.group_length[static_cast<std::size_t>(ics.num_groups)] = 1;
                ++ics.num_groups;
            }
        }
        ics.swb_offset = layout_->short_offsets;
        ics.tns_max_bands = layout_->tns_max_short;
    } else {
        ics.max_sfb = static_cast<int>(br.read(6));
        ics.num_windows = 1;
        ics.num_groups = 1;
        ics.group_length.fill(0);
        ics.group_length[0] = 1;
        ics.swb_offset = layout_->long_offsets;
        ics.tns_max_bands = layout_->tns_max_long;
        if (br.read_bit()) {
            return ERROR_INVALIDDATA;
        }
    }
    ics.num_swb = static_cast<int>(ics.swb_offset.size()) - 1;
    if (ics.max_sfb > ics.num_swb || br.overrun()) {
        return ERROR_INVALIDDATA;
    }
    return 0;
}

int ChannelDecoder::parse_sections(BitReader &br, ChannelData &ch) const {
    const IcsInfo &ics = ch.ics;
    const int len_bits = ics.window_sequence == EIGHT_SHORT_SEQUENCE ? 3 : 5;
    const int escape = (1 << len_bits) - 1;
    for (int g = 0; g < ics.num_groups; ++g) {
        auto &types = ch.band_type[static_cast<std::size_t>(g)];
        types.fill(ZERO_HCB);
        int band = 0;
        while (band < ics.max_sfb) {
            const int cb = static_cast<int>(br.read(4));
            if (cb == RESERVED_HCB) {
                return ERROR_INVALIDDATA;
            }
            int length = 0;
            while (true) {
                const int increment = static_cast<int>(br.read(len_bits));
                if (br.overrun()) {
                    return ERROR_INVALIDDATA;
                }
                length += increment;
                if (increment != escape) {
                    break;
                }
            }
            if (band + length > ics.max_sfb) {
                return ERROR_INVALIDDATA;
            }
            for (int k = 0; k < length; ++k) {
                types[static_cast<std::size_t>(band + k)] = static_cast<std::uint8_t>(cb);
            }
            band += length;
        }
    }
    return 0;
}

int ChannelDecoder::parse_scalefactors(BitReader &br, ChannelData &ch, int global_gain) const {
    const IcsInfo &ics = ch.ics;
    const HuffmanDecoder &huff = scalefactor_decoder();
    int sf = global_gain;
    int position = 0;
    int noise = global_gain - 90;
    bool first_noise = true;
    for (int g = 0; g < ics.num_groups; ++g) {
        const auto &types = ch.band_type[static_cast<std::size_t>(g)];
        auto &scale = ch.scale[static_cast<std::size_t>(g)];
        for (int b = 0; b < ics.max_sfb; ++b) {
            const int cb = types[static_cast<std::size_t>(b)];
            int value = 0;
            if (cb == ZERO_HCB) {
                value = 0;
            } else if (cb == INTENSITY_HCB || cb == INTENSITY_HCB2) {
                const int delta = huff.decode(br);
                if (delta < 0) {
                    return ERROR_INVALIDDATA;
                }
                position += delta - 60;
                if (position < -255 || position > 255) {
                    return ERROR_INVALIDDATA;
                }
                value = position;
            } else if (cb == NOISE_HCB) {
                if (first_noise) {
                    noise += static_cast<int>(br.read(9)) - 256;
                    first_noise = false;
                } else {
                    const int delta = huff.decode(br);
                    if (delta < 0) {
                        return ERROR_INVALIDDATA;
                    }
                    noise += delta - 60;
                }
                if (noise < -256 || noise > 511) {
                    return ERROR_INVALIDDATA;
                }
                value = noise;
            } else {
                const int delta = huff.decode(br);
                if (delta < 0) {
                    return ERROR_INVALIDDATA;
                }
                sf += delta - 60;
                if (sf < 0 || sf > 255) {
                    return ERROR_INVALIDDATA;
                }
                value = sf;
            }
            scale[static_cast<std::size_t>(b)] = value;
        }
    }
    return br.overrun() ? ERROR_INVALIDDATA : 0;
}

int ChannelDecoder::parse_tns(BitReader &br, ChannelData &ch) const {
    const IcsInfo &ics = ch.ics;
    const bool is_short = ics.window_sequence == EIGHT_SHORT_SEQUENCE;
    const int max_order = is_short ? max_tns_order_short : max_tns_order_long;
    const double half_pi = std::numbers::pi / 2.0;
    for (int w = 0; w < ics.num_windows; ++w) {
        const int count = static_cast<int>(br.read(is_short ? 1 : 2));
        ch.tns_filter_count[static_cast<std::size_t>(w)] = count;
        if (count == 0) {
            continue;
        }
        const int resolution = static_cast<int>(br.read(1)) + 3;
        for (int f = 0; f < count; ++f) {
            TnsFilter &filter = ch.tns[static_cast<std::size_t>(w)][static_cast<std::size_t>(f)];
            filter.length = static_cast<int>(br.read(is_short ? 4 : 6));
            filter.order = static_cast<int>(br.read(is_short ? 3 : 5));
            if (filter.order > max_order) {
                return ERROR_INVALIDDATA;
            }
            if (filter.order == 0) {
                continue;
            }
            filter.reverse = br.read_bit();
            const int compress = static_cast<int>(br.read(1));
            const int bits = resolution - compress;
            const double pos_factor = ((1 << (resolution - 1)) - 0.5) / half_pi;
            const double neg_factor = ((1 << (resolution - 1)) + 0.5) / half_pi;
            std::array<double, max_tns_order + 1> parcor{};
            for (int i = 0; i < filter.order; ++i) {
                int raw = static_cast<int>(br.read(bits));
                if (raw & (1 << (bits - 1))) {
                    raw -= 1 << bits;
                }
                parcor[static_cast<std::size_t>(i)] = std::sin(raw / (raw >= 0 ? pos_factor : neg_factor));
            }
            std::array<double, max_tns_order + 1> a{};
            std::array<double, max_tns_order + 1> next{};
            a[0] = 1.0;
            for (int m = 1; m <= filter.order; ++m) {
                const double k = parcor[static_cast<std::size_t>(m - 1)];
                next[0] = 1.0;
                for (int i = 1; i < m; ++i) {
                    next[static_cast<std::size_t>(i)] = a[static_cast<std::size_t>(i)] + k * a[static_cast<std::size_t>(m - i)];
                }
                next[static_cast<std::size_t>(m)] = k;
                a = next;
            }
            for (int i = 0; i <= filter.order; ++i) {
                filter.lpc[static_cast<std::size_t>(i)] = static_cast<float>(a[static_cast<std::size_t>(i)]);
            }
        }
    }
    return br.overrun() ? ERROR_INVALIDDATA : 0;
}

int ChannelDecoder::parse_spectral(BitReader &br, const ChannelData &ch, std::array<int, frame_length> &quant) const {
    const IcsInfo &ics = ch.ics;
    const bool is_short = ics.window_sequence == EIGHT_SHORT_SEQUENCE;
    int window = 0;
    for (int g = 0; g < ics.num_groups; ++g) {
        const int group_len = ics.group_length[static_cast<std::size_t>(g)];
        for (int b = 0; b < ics.max_sfb; ++b) {
            const int cb = ch.band_type[static_cast<std::size_t>(g)][static_cast<std::size_t>(b)];
            if (cb == ZERO_HCB || cb >= NOISE_HCB) {
                continue;
            }
            const HuffmanDecoder &huff = spectral_decoder(cb);
            const int lo = ics.swb_offset[static_cast<std::size_t>(b)];
            const int hi = ics.swb_offset[static_cast<std::size_t>(b + 1)];
            for (int w = 0; w < group_len; ++w) {
                int *out = quant.data() + (is_short ? (window + w) * short_length : 0);
                for (int k = lo; k < hi;) {
                    const int index = huff.decode(br);
                    if (index < 0) {
                        return ERROR_INVALIDDATA;
                    }
                    if (cb <= 4) {
                        int v[4] = {index / 27, (index / 9) % 3, (index / 3) % 3, index % 3};
                        if (cb <= 2) {
                            for (int &x : v) {
                                x -= 1;
                            }
                        } else {
                            for (int &x : v) {
                                if (x != 0 && br.read_bit()) {
                                    x = -x;
                                }
                            }
                        }
                        out[k] = v[0];
                        out[k + 1] = v[1];
                        out[k + 2] = v[2];
                        out[k + 3] = v[3];
                        k += 4;
                    } else {
                        int v[2];
                        if (cb <= 6) {
                            v[0] = index / 9 - 4;
                            v[1] = index % 9 - 4;
                        } else {
                            const int mod = cb <= 8 ? 8 : (cb <= 10 ? 13 : 17);
                            v[0] = index / mod;
                            v[1] = index % mod;
                            bool negative[2] = {false, false};
                            for (int i = 0; i < 2; ++i) {
                                if (v[i] != 0) {
                                    negative[i] = br.read_bit();
                                }
                            }
                            if (cb == ESC_HCB) {
                                for (int &x : v) {
                                    if (x == 16) {
                                        const int ret = read_escape(br, x);
                                        if (ret < 0) {
                                            return ret;
                                        }
                                    }
                                }
                            }
                            for (int i = 0; i < 2; ++i) {
                                if (negative[i]) {
                                    v[i] = -v[i];
                                }
                            }
                        }
                        out[k] = v[0];
                        out[k + 1] = v[1];
                        k += 2;
                    }
                }
            }
        }
        window += group_len;
    }
    return br.overrun() ? ERROR_INVALIDDATA : 0;
}

void ChannelDecoder::dequantize(ChannelData &ch, const std::array<int, frame_length> &quant) const {
    const IcsInfo &ics = ch.ics;
    const bool is_short = ics.window_sequence == EIGHT_SHORT_SEQUENCE;
    ch.coef.fill(0.0f);
    const int max_q = static_cast<int>(pow43_.size()) - 1;
    int window = 0;
    for (int g = 0; g < ics.num_groups; ++g) {
        const int group_len = ics.group_length[static_cast<std::size_t>(g)];
        for (int b = 0; b < ics.max_sfb; ++b) {
            const int cb = ch.band_type[static_cast<std::size_t>(g)][static_cast<std::size_t>(b)];
            if (cb == ZERO_HCB || cb >= NOISE_HCB) {
                continue;
            }
            const float gain = gain_[static_cast<std::size_t>(ch.scale[static_cast<std::size_t>(g)][static_cast<std::size_t>(b)])];
            const int lo = ics.swb_offset[static_cast<std::size_t>(b)];
            const int hi = ics.swb_offset[static_cast<std::size_t>(b + 1)];
            for (int w = 0; w < group_len; ++w) {
                const int base = is_short ? (window + w) * short_length : 0;
                for (int k = base + lo; k < base + hi; ++k) {
                    const int q = quant[static_cast<std::size_t>(k)];
                    const int mag = std::min(q < 0 ? -q : q, max_q);
                    const float v = pow43_[static_cast<std::size_t>(mag)] * gain;
                    ch.coef[static_cast<std::size_t>(k)] = q < 0 ? -v : v;
                }
            }
        }
        window += group_len;
    }
}

int ChannelDecoder::decode_ics(BitReader &br, ChannelData &ch, bool common_window) {
    const int global_gain = static_cast<int>(br.read(8));
    int ret = 0;
    if (!common_window) {
        ret = parse_ics_info(br, ch.ics);
        if (ret < 0) {
            return ret;
        }
    }
    if ((ret = parse_sections(br, ch)) < 0) {
        return ret;
    }
    if ((ret = parse_scalefactors(br, ch, global_gain)) < 0) {
        return ret;
    }
    const IcsInfo &ics = ch.ics;
    PulseData pulse;
    if (br.read_bit()) {
        if (ics.window_sequence == EIGHT_SHORT_SEQUENCE) {
            return ERROR_INVALIDDATA;
        }
        pulse.count = static_cast<int>(br.read(2)) + 1;
        const int start_band = static_cast<int>(br.read(6));
        if (start_band >= ics.num_swb) {
            return ERROR_INVALIDDATA;
        }
        int position = ics.swb_offset[static_cast<std::size_t>(start_band)];
        for (int i = 0; i < pulse.count; ++i) {
            position += static_cast<int>(br.read(5));
            if (position >= frame_length) {
                return ERROR_INVALIDDATA;
            }
            pulse.position[static_cast<std::size_t>(i)] = position;
            pulse.amplitude[static_cast<std::size_t>(i)] = static_cast<int>(br.read(4));
        }
    }
    ch.tns_present = br.read_bit();
    ch.tns_filter_count.fill(0);
    if (ch.tns_present) {
        if ((ret = parse_tns(br, ch)) < 0) {
            return ret;
        }
    }
    if (br.read_bit()) {
        return ERROR_INVALIDDATA;
    }
    std::array<int, frame_length> quant{};
    if ((ret = parse_spectral(br, ch, quant)) < 0) {
        return ret;
    }
    for (int i = 0; i < pulse.count; ++i) {
        int &q = quant[static_cast<std::size_t>(pulse.position[static_cast<std::size_t>(i)])];
        const int amp = pulse.amplitude[static_cast<std::size_t>(i)];
        q = q > 0 ? q + amp : q - amp;
    }
    dequantize(ch, quant);
    return 0;
}

float ChannelDecoder::next_random() {
    random_state_ = random_state_ * 1664525u + 1013904223u;
    return static_cast<float>(static_cast<std::int32_t>(random_state_));
}

void ChannelDecoder::fill_noise(ChannelData &ch, int group, int band, const ChannelData *correlated) {
    const IcsInfo &ics = ch.ics;
    const bool is_short = ics.window_sequence == EIGHT_SHORT_SEQUENCE;
    const int first = first_window_of_group(ics, group);
    const int lo = ics.swb_offset[static_cast<std::size_t>(band)];
    const int hi = ics.swb_offset[static_cast<std::size_t>(band + 1)];
    const int energy_index = ch.scale[static_cast<std::size_t>(group)][static_cast<std::size_t>(band)];
    const double target = std::exp2(energy_index / 4.0);
    for (int w = 0; w < ics.group_length[static_cast<std::size_t>(group)]; ++w) {
        const int base = (is_short ? (first + w) * short_length : 0);
        float *dst = ch.coef.data() + base;
        if (correlated != nullptr) {
            const float *src = correlated->coef.data() + base;
            const int src_index = correlated->scale[static_cast<std::size_t>(group)][static_cast<std::size_t>(band)];
            const float ratio = static_cast<float>(std::exp2((energy_index - src_index) / 4.0));
            for (int k = lo; k < hi; ++k) {
                dst[k] = src[k] * ratio;
            }
            continue;
        }
        double energy = 0.0;
        for (int k = lo; k < hi; ++k) {
            const float r = next_random();
            dst[k] = r;
            energy += static_cast<double>(r) * r;
        }
        const float scale = energy > 0.0 ? static_cast<float>(target / std::sqrt(energy)) : 0.0f;
        for (int k = lo; k < hi; ++k) {
            dst[k] *= scale;
        }
    }
}

void ChannelDecoder::apply_tns(ChannelData &ch) const {
    if (!ch.tns_present) {
        return;
    }
    const IcsInfo &ics = ch.ics;
    const bool is_short = ics.window_sequence == EIGHT_SHORT_SEQUENCE;
    const int limit = std::min(ics.tns_max_bands, ics.max_sfb);
    for (int w = 0; w < ics.num_windows; ++w) {
        float *spec = ch.coef.data() + (is_short ? w * short_length : 0);
        int bottom = ics.num_swb;
        for (int f = 0; f < ch.tns_filter_count[static_cast<std::size_t>(w)]; ++f) {
            const TnsFilter &filter = ch.tns[static_cast<std::size_t>(w)][static_cast<std::size_t>(f)];
            const int top = bottom;
            bottom = std::max(top - filter.length, 0);
            if (filter.order == 0) {
                continue;
            }
            const int start = ics.swb_offset[static_cast<std::size_t>(std::min(bottom, limit))];
            const int end = ics.swb_offset[static_cast<std::size_t>(std::min(top, limit))];
            const int size = end - start;
            if (size <= 0) {
                continue;
            }
            const int step = filter.reverse ? -1 : 1;
            int pos = filter.reverse ? end - 1 : start;
            std::array<float, max_tns_order> state{};
            for (int i = 0; i < size; ++i, pos += step) {
                float y = spec[pos];
                for (int j = 0; j < filter.order; ++j) {
                    y -= filter.lpc[static_cast<std::size_t>(j + 1)] * state[static_cast<std::size_t>(j)];
                }
                for (int j = filter.order - 1; j > 0; --j) {
                    state[static_cast<std::size_t>(j)] = state[static_cast<std::size_t>(j - 1)];
                }
                state[0] = y;
                spec[pos] = y;
            }
        }
    }
}

}
