#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace nx::aac {

struct HuffCode {
    std::uint32_t code;
    std::uint8_t length;
};

struct HuffCodebook {
    std::span<const HuffCode> codes;
};

struct BandLayout {
    std::span<const std::uint16_t> long_offsets;
    std::span<const std::uint16_t> short_offsets;
    int tns_max_long;
    int tns_max_short;
};

extern const HuffCodebook scalefactor_codebook;
extern const std::array<HuffCodebook, 11> spectral_codebooks;
extern const std::array<BandLayout, 13> band_layouts;

}
