#pragma once

#include "decoders/aac/aac_bitreader.hpp"
#include "decoders/aac/aac_tables.hpp"

#include <cstdint>
#include <vector>

namespace nx::aac {

class HuffmanDecoder {
public:
    HuffmanDecoder() = default;
    explicit HuffmanDecoder(const HuffCodebook &book, int root_bits = 9);

    int decode(BitReader &br) const {
        std::uint32_t base = 0;
        int width = root_bits_;
        for (int depth = 0; depth < max_depth; ++depth) {
            const Entry &e = entries_[base + br.peek(width)];
            if (e.sub_bits == 0) {
                if (e.length == 0) {
                    return -1;
                }
                br.skip(e.length);
                return e.symbol;
            }
            br.skip(static_cast<std::size_t>(width));
            base = e.next;
            width = e.sub_bits;
        }
        return -1;
    }

private:
    static constexpr int max_depth = 6;

    struct Entry {
        std::int16_t symbol = 0;
        std::uint8_t length = 0;
        std::uint8_t sub_bits = 0;
        std::uint32_t next = 0;
    };

    struct Item {
        std::uint32_t code;
        int length;
        int symbol;
    };

    std::uint32_t build_level(const std::vector<Item> &items, int width);

    std::vector<Entry> entries_;
    int root_bits_ = 0;
};

const HuffmanDecoder &scalefactor_decoder();
const HuffmanDecoder &spectral_decoder(int codebook);

}
