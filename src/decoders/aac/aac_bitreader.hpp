#pragma once

#include <cstddef>
#include <cstdint>

namespace nx::aac {

class BitReader {
public:
    BitReader(const std::uint8_t *data, std::size_t size) : data_(data), size_(size), total_bits_(size * 8) {}

    std::uint32_t peek(int n) const {
        if (n <= 0) {
            return 0;
        }
        const std::size_t byte = pos_ >> 3;
        std::uint64_t word = 0;
        if (byte + 8 <= size_) {
            for (int i = 0; i < 8; ++i) {
                word = (word << 8) | data_[byte + static_cast<std::size_t>(i)];
            }
        } else {
            for (std::size_t i = 0; i < 8; ++i) {
                word = (word << 8) | (byte + i < size_ ? data_[byte + i] : 0u);
            }
        }
        word <<= (pos_ & 7);
        return static_cast<std::uint32_t>(word >> (64 - n));
    }

    void skip(std::size_t n) {
        pos_ += n;
        if (pos_ > total_bits_) {
            pos_ = total_bits_;
            overrun_ = true;
        }
    }

    std::uint32_t read(int n) {
        const std::uint32_t v = peek(n);
        skip(static_cast<std::size_t>(n));
        return v;
    }

    bool read_bit() { return read(1) != 0; }

    void align() { skip((8 - (pos_ & 7)) & 7); }

    std::size_t position() const { return pos_; }
    std::size_t remaining() const { return total_bits_ - pos_; }
    bool overrun() const { return overrun_; }

private:
    const std::uint8_t *data_;
    std::size_t size_;
    std::size_t total_bits_;
    std::size_t pos_ = 0;
    bool overrun_ = false;
};

}
