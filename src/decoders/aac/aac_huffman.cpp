#include "decoders/aac/aac_huffman.hpp"

#include <algorithm>
#include <array>
#include <map>

namespace nx::aac {

HuffmanDecoder::HuffmanDecoder(const HuffCodebook &book, int root_bits) : root_bits_(root_bits) {
    std::vector<Item> items;
    items.reserve(book.codes.size());
    for (std::size_t i = 0; i < book.codes.size(); ++i) {
        items.push_back({book.codes[i].code, book.codes[i].length, static_cast<int>(i)});
    }
    build_level(items, root_bits_);
}

std::uint32_t HuffmanDecoder::build_level(const std::vector<Item> &items, int width) {
    const auto base = static_cast<std::uint32_t>(entries_.size());
    const std::uint32_t slots = 1u << width;
    entries_.resize(entries_.size() + slots);
    std::map<std::uint32_t, std::vector<Item>> longer;
    for (const Item &item : items) {
        if (item.length <= width) {
            const int spare = width - item.length;
            const std::uint32_t first = item.code << spare;
            for (std::uint32_t k = 0; k < (1u << spare); ++k) {
                Entry &e = entries_[base + first + k];
                e.symbol = static_cast<std::int16_t>(item.symbol);
                e.length = static_cast<std::uint8_t>(item.length);
                e.sub_bits = 0;
            }
        } else {
            const int rest = item.length - width;
            longer[item.code >> rest].push_back({item.code & ((1u << rest) - 1u), rest, item.symbol});
        }
    }
    for (const auto &[prefix, group] : longer) {
        int deepest = 0;
        for (const Item &item : group) {
            deepest = std::max(deepest, item.length);
        }
        const int sub_width = std::min(deepest, 8);
        const std::uint32_t next = build_level(group, sub_width);
        Entry &e = entries_[base + prefix];
        e.sub_bits = static_cast<std::uint8_t>(sub_width);
        e.length = static_cast<std::uint8_t>(width);
        e.next = next;
    }
    return base;
}

namespace {

struct DecoderSet {
    HuffmanDecoder scalefactor{scalefactor_codebook};
    std::array<HuffmanDecoder, 11> spectral;

    DecoderSet() {
        for (std::size_t i = 0; i < spectral.size(); ++i) {
            spectral[i] = HuffmanDecoder(spectral_codebooks[i]);
        }
    }
};

const DecoderSet &decoder_set() {
    static const DecoderSet set;
    return set;
}

}

const HuffmanDecoder &scalefactor_decoder() { return decoder_set().scalefactor; }

const HuffmanDecoder &spectral_decoder(int codebook) { return decoder_set().spectral[static_cast<std::size_t>(codebook - 1)]; }

}
