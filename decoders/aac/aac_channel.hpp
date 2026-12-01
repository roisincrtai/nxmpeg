#pragma once

#include "decoders/aac/aac_bitreader.hpp"
#include "decoders/aac/aac_tables.hpp"

#include <array>
#include <cstdint>
#include <span>

namespace nx::aac {

enum WindowSequence { ONLY_LONG_SEQUENCE = 0, LONG_START_SEQUENCE = 1, EIGHT_SHORT_SEQUENCE = 2, LONG_STOP_SEQUENCE = 3 };

constexpr int ZERO_HCB = 0;
constexpr int ESC_HCB = 11;
constexpr int RESERVED_HCB = 12;
constexpr int NOISE_HCB = 13;
constexpr int INTENSITY_HCB2 = 14;
constexpr int INTENSITY_HCB = 15;

constexpr int max_windows = 8;
constexpr int max_bands = 64;
constexpr int frame_length = 1024;
constexpr int short_length = 128;
constexpr int max_tns_filters = 4;
constexpr int max_tns_order = 20;

struct IcsInfo {
    int window_sequence = ONLY_LONG_SEQUENCE;
    int window_shape = 0;
    int max_sfb = 0;
    int num_windows = 1;
    int num_groups = 1;
    std::array<int, max_windows> group_length{1};
    std::span<const std::uint16_t> swb_offset;
    int num_swb = 0;
    int tns_max_bands = 0;
};

struct TnsFilter {
    int length = 0;
    int order = 0;
    bool reverse = false;
    std::array<float, max_tns_order + 1> lpc{};
};

struct ChannelData {
    IcsInfo ics;
    std::array<std::array<std::uint8_t, max_bands>, max_windows> band_type{};
    std::array<std::array<int, max_bands>, max_windows> scale{};
    bool tns_present = false;
    std::array<int, max_windows> tns_filter_count{};
    std::array<std::array<TnsFilter, max_tns_filters>, max_windows> tns{};
    alignas(16) std::array<float, frame_length> coef{};
};

class ChannelDecoder {
public:
    ChannelDecoder();

    void set_band_layout(const BandLayout &layout) { layout_ = &layout; }

    int parse_ics_info(BitReader &br, IcsInfo &ics) const;
    int decode_ics(BitReader &br, ChannelData &ch, bool common_window);

    void fill_noise(ChannelData &ch, int group, int band, const ChannelData *correlated);
    void apply_tns(ChannelData &ch) const;

private:
    int parse_sections(BitReader &br, ChannelData &ch) const;
    int parse_scalefactors(BitReader &br, ChannelData &ch, int global_gain) const;
    int parse_tns(BitReader &br, ChannelData &ch) const;
    int parse_spectral(BitReader &br, const ChannelData &ch, std::array<int, frame_length> &quant) const;
    void dequantize(ChannelData &ch, const std::array<int, frame_length> &quant) const;

    float next_random();

    const BandLayout *layout_ = nullptr;
    std::array<float, 8208> pow43_{};
    std::array<float, 256> gain_{};
    std::uint32_t random_state_ = 0x2545f491u;
};

}
