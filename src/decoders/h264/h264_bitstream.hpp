#pragma once

#include "decoders/h264/h264_tables.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nx::h264 {

inline void nal_to_rbsp(const std::uint8_t *src, std::size_t size, std::vector<std::uint8_t> &out) {
    out.clear();
    out.reserve(size);
    int zeros = 0;
    for (std::size_t i = 0; i < size; ++i) {
        const std::uint8_t b = src[i];
        if (zeros >= 2 && b == 3) {
            zeros = 0;
            continue;
        }
        out.push_back(b);
        zeros = b == 0 ? zeros + 1 : 0;
    }
}

class BitReader {
public:
    BitReader() = default;
    BitReader(const std::uint8_t *data, std::size_t size) : data_(data), size_bits_(size * 8) {}

    std::size_t pos() const { return pos_; }
    std::size_t size_bits() const { return size_bits_; }
    bool overrun() const { return pos_ > size_bits_; }
    std::size_t bits_left() const { return pos_ < size_bits_ ? size_bits_ - pos_ : 0; }

    std::uint32_t peek(int n) const {
        if (n == 0) {
            return 0;
        }
        std::uint64_t v = 0;
        const std::size_t byte = pos_ >> 3;
        const std::size_t total = size_bits_ >> 3;
        for (int i = 0; i < 8; ++i) {
            v = (v << 8) | (byte + i < total ? data_[byte + i] : 0);
        }
        v <<= (pos_ & 7);
        return static_cast<std::uint32_t>(v >> (64 - n));
    }

    void skip(std::size_t n) { pos_ += n; }

    std::uint32_t read(int n) {
        const std::uint32_t v = peek(n);
        pos_ += static_cast<std::size_t>(n);
        return v;
    }

    bool flag() { return read(1) != 0; }

    std::uint32_t ue() {
        int zeros = 0;
        while (zeros < 32 && read(1) == 0) {
            ++zeros;
            if (overrun()) {
                return 0;
            }
        }
        if (zeros >= 32) {
            pos_ = size_bits_ + 1;
            return 0;
        }
        if (zeros == 0) {
            return 0;
        }
        const std::uint64_t v = (std::uint64_t{1} << zeros) - 1 + read(zeros);
        return v > 0xffffffffu ? 0xffffffffu : static_cast<std::uint32_t>(v);
    }

    std::int32_t se() {
        const std::uint32_t k = ue();
        if (k & 1) {
            return static_cast<std::int32_t>((k >> 1) + 1);
        }
        return -static_cast<std::int32_t>(k >> 1);
    }

    void align() { pos_ = (pos_ + 7) & ~std::size_t{7}; }

    bool more_rbsp_data() const {
        if (pos_ >= size_bits_) {
            return false;
        }
        std::size_t last = size_bits_;
        const std::size_t total = size_bits_ >> 3;
        std::size_t byte = total;
        while (byte > 0 && data_[byte - 1] == 0) {
            --byte;
        }
        if (byte == 0) {
            return false;
        }
        const std::uint8_t b = data_[byte - 1];
        last = (byte - 1) * 8 + (7 - static_cast<std::size_t>(std::countr_zero(b)));
        return pos_ < last;
    }

    const std::uint8_t *data() const { return data_; }

private:
    const std::uint8_t *data_ = nullptr;
    std::size_t size_bits_ = 0;
    std::size_t pos_ = 0;
};

class Cabac {
public:
    void init(const std::uint8_t *data, std::size_t size) {
        data_ = data;
        size_ = size;
        at_ = 0;
        value_ = 0;
        bits_ = -9;
        range_ = 510;
        refill();
    }

    int decision(std::uint8_t &state) {
        if (bits_ < 8) {
            refill();
        }
        const unsigned s = state >> 1;
        unsigned mps = state & 1u;
        const std::uint32_t lps = range_tab_lps[s][(range_ >> 6) & 3];
        range_ -= lps;
        const std::uint64_t scaled = static_cast<std::uint64_t>(range_) << bits_;
        if (value_ < scaled) {
            state = static_cast<std::uint8_t>(((s < 62 ? s + 1 : 62) << 1) | mps);
            if (range_ < 256) {
                range_ <<= 1;
                bits_ -= 1;
            }
            return static_cast<int>(mps);
        }
        value_ -= scaled;
        range_ = lps;
        const int bin = static_cast<int>(mps ^ 1u);
        if (s == 0) {
            mps ^= 1u;
        }
        state = static_cast<std::uint8_t>((trans_idx_lps[s] << 1) | mps);
        const int shift = std::countl_zero(range_) - 23;
        range_ <<= shift;
        bits_ -= shift;
        return bin;
    }

    int bypass() {
        if (bits_ < 8) {
            refill();
        }
        bits_ -= 1;
        const std::uint64_t scaled = static_cast<std::uint64_t>(range_) << bits_;
        if (value_ >= scaled) {
            value_ -= scaled;
            return 1;
        }
        return 0;
    }

    int terminate() {
        if (bits_ < 8) {
            refill();
        }
        range_ -= 2;
        const std::uint64_t scaled = static_cast<std::uint64_t>(range_) << bits_;
        if (value_ >= scaled) {
            return 1;
        }
        if (range_ < 256) {
            range_ <<= 1;
            bits_ -= 1;
        }
        return 0;
    }

    std::size_t consumed_bits() const {
        return at_ * 8 - static_cast<std::size_t>(bits_);
    }

    bool overrun() const { return at_ > size_ + 8; }

private:
    void refill() {
        while (bits_ < 47) {
            value_ = (value_ << 8) | (at_ < size_ ? data_[at_] : 0u);
            ++at_;
            bits_ += 8;
        }
    }

    const std::uint8_t *data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t at_ = 0;
    std::uint64_t value_ = 0;
    int bits_ = 0;
    std::uint32_t range_ = 510;
};

}
