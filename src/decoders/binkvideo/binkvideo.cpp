#include "decoders/binkvideo/binkvideo_tables.hpp"
#include "libnxcodec/codec_internal.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <numbers>

namespace nx {

namespace {

constexpr std::uint32_t kFlagGray = 1u << 17;
constexpr std::uint32_t kFlagAlpha = 1u << 20;
constexpr int kMaxDimension = 32767;
constexpr std::int64_t kMaxPixels = std::int64_t{1} << 26;
constexpr std::size_t kPadding = 8;
constexpr int kWrapMargin = 16;
constexpr int kTypeRuns[4] = {4, 8, 12, 32};

enum BlockType {
    BLOCK_SKIP,
    BLOCK_SCALED,
    BLOCK_MOTION,
    BLOCK_RUN,
    BLOCK_RESIDUE,
    BLOCK_INTRA,
    BLOCK_FILL,
    BLOCK_INTER,
    BLOCK_PATTERN,
    BLOCK_RAW,
    BLOCK_TYPES,
};

struct CodeEntry {
    std::uint8_t length = 0;
    std::uint8_t rank = 0;
};

using CodeTable = std::array<CodeEntry, 1 << binkvideo::kMaxCodeLength>;

constexpr std::array<CodeTable, 16> make_code_tables() {
    std::array<CodeTable, 16> tables{};
    for (std::size_t tree = 0; tree < 16; ++tree) {
        for (std::size_t rank = 0; rank < 16; ++rank) {
            const std::size_t length = binkvideo::kCodeLengths[tree][rank];
            for (std::size_t i = binkvideo::kCodeBits[tree][rank]; i < tables[tree].size(); i += std::size_t{1} << length) {
                tables[tree][i] = {static_cast<std::uint8_t>(length), static_cast<std::uint8_t>(rank)};
            }
        }
    }
    return tables;
}

constexpr std::array<CodeTable, 16> kCodeTables = make_code_tables();

using QuantiserTable = std::array<std::array<float, 64>, 16>;

QuantiserTable make_quantisers(const std::array<std::uint8_t, 64> &matrix) {
    QuantiserTable table{};
    for (std::size_t q = 0; q < 16; ++q) {
        for (std::size_t i = 0; i < 64; ++i) {
            table[q][i] = static_cast<float>(binkvideo::kQuantiserSteps[q] * matrix[binkvideo::kScan[i]] / 16.0);
        }
    }
    return table;
}

const QuantiserTable kIntraQuantisers = make_quantisers(binkvideo::kIntraMatrix);
const QuantiserTable kInterQuantisers = make_quantisers(binkvideo::kInterMatrix);

class BitReader {
public:
    BitReader() = default;
    BitReader(const std::uint8_t *data, std::size_t size) : data_(data), size_(size) {}

    std::uint32_t peek() const {
        const std::uint8_t *p = data_ + std::min(pos_ >> 3, size_);
        std::uint64_t value = 0;
        for (std::size_t i = 0; i < 8; ++i) {
            value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
        }
        return static_cast<std::uint32_t>(value >> (pos_ & 7));
    }

    void skip(int count) { pos_ += static_cast<std::size_t>(count); }

    std::uint32_t get(int count) {
        const std::uint32_t value = peek() & ((1u << count) - 1);
        skip(count);
        return value;
    }

    bool bit() { return get(1) != 0; }

    int apply_sign(int value) { return value != 0 && bit() ? -value : value; }

    void align() { pos_ = (pos_ + 31) & ~std::size_t{31}; }
    bool overrun() const { return pos_ > size_ * 8; }

private:
    const std::uint8_t *data_ = nullptr;
    std::size_t size_ = 0;
    std::size_t pos_ = 0;
};

class Tree {
public:
    bool read(BitReader &bits) {
        const std::uint32_t index = bits.get(4);
        codes_ = &kCodeTables[index];
        for (std::size_t i = 0; i < 16; ++i) {
            symbols_[i] = static_cast<std::uint8_t>(i);
        }
        if (index == 0) {
            return true;
        }
        if (bits.bit()) {
            const std::size_t listed = bits.get(3) + 1;
            std::uint32_t used = 0;
            for (std::size_t i = 0; i < listed; ++i) {
                const std::uint32_t symbol = bits.get(4);
                if (used & (1u << symbol)) {
                    return false;
                }
                used |= 1u << symbol;
                symbols_[i] = static_cast<std::uint8_t>(symbol);
            }
            std::size_t at = listed;
            for (std::uint32_t symbol = 0; symbol < 16; ++symbol) {
                if (!(used & (1u << symbol))) {
                    symbols_[at++] = static_cast<std::uint8_t>(symbol);
                }
            }
            return true;
        }
        const std::uint32_t depth = bits.get(2);
        for (std::uint32_t level = 0; level <= depth; ++level) {
            const std::size_t half = std::size_t{1} << level;
            std::array<std::uint8_t, 16> merged{};
            for (std::size_t start = 0; start < 16; start += 2 * half) {
                std::size_t a = start;
                std::size_t b = start + half;
                for (std::size_t i = start; i < start + 2 * half; ++i) {
                    const bool second = a == start + half || (b < start + 2 * half && bits.bit());
                    merged[i] = symbols_[second ? b++ : a++];
                }
            }
            symbols_ = merged;
        }
        return true;
    }

    int decode(BitReader &bits) const {
        const CodeEntry entry = (*codes_)[bits.peek() & ((1u << binkvideo::kMaxCodeLength) - 1)];
        bits.skip(entry.length);
        return symbols_[entry.rank];
    }

private:
    const CodeTable *codes_ = nullptr;
    std::array<std::uint8_t, 16> symbols_{};
};

template <typename Value>
class Bundle {
public:
    void reset(int capacity) {
        count_bits_ = std::bit_width(static_cast<unsigned>(capacity));
        values_.resize(std::size_t{1} << count_bits_);
        size_ = next_ = 0;
        ended_ = false;
    }

    std::size_t refill(BitReader &bits) {
        if (ended_ || next_ < size_) {
            return 0;
        }
        next_ = 0;
        size_ = bits.get(count_bits_);
        ended_ = size_ == 0;
        return size_;
    }

    Value *data() { return values_.data(); }
    bool has(std::size_t count) const { return size_ - next_ >= count; }
    Value take() { return values_[next_++]; }
    const Value *take(std::size_t count) {
        next_ += count;
        return values_.data() + next_ - count;
    }

private:
    int count_bits_ = 0;
    std::vector<Value> values_;
    std::size_t size_ = 0;
    std::size_t next_ = 0;
    bool ended_ = false;
};

struct Plane {
    int width = 0;
    int height = 0;
    int stride = 0;
    std::vector<std::uint8_t> pixels;

    void init(int blocks_wide, int blocks_high, std::uint8_t value) {
        width = stride = (blocks_wide + (blocks_wide & 1)) * 8;
        height = (blocks_high + (blocks_high & 1)) * 8;
        pixels.assign(static_cast<std::size_t>(stride) * static_cast<std::size_t>(height), value);
    }

    std::uint8_t *at(int x, int y) { return pixels.data() + static_cast<std::ptrdiff_t>(y) * stride + x; }
    const std::uint8_t *at(int x, int y) const { return pixels.data() + static_cast<std::ptrdiff_t>(y) * stride + x; }
};

void copy_block(std::uint8_t *dst, const std::uint8_t *src, int stride) {
    for (int y = 0; y < 8; ++y, dst += stride, src += stride) {
        std::memcpy(dst, src, 8);
    }
}

std::uint8_t to_pixel(float value) {
    return static_cast<std::uint8_t>(std::clamp(value, 0.0f, 255.0f) + 0.5f);
}

const std::array<float, 8> kCosines = [] {
    std::array<float, 8> values{};
    for (std::size_t i = 0; i < 8; ++i) {
        values[i] = static_cast<float>(0.5 * std::cos(static_cast<double>(i) * std::numbers::pi / 16.0));
    }
    return values;
}();

std::uint8_t wrap_pixel(float value) {
    const int rounded = static_cast<int>(std::lrint(std::clamp(value, -1048576.0f, 1048576.0f)));
    if (rounded < -kWrapMargin || rounded > 255 + kWrapMargin) {
        return static_cast<std::uint8_t>(rounded & 255);
    }
    return static_cast<std::uint8_t>(std::clamp(rounded, 0, 255));
}

void idct_columns(const float *in, float *out) {
    const float c1 = kCosines[1], c2 = kCosines[2], c3 = kCosines[3], c4 = kCosines[4];
    const float c5 = kCosines[5], c6 = kCosines[6], c7 = kCosines[7];
    for (int x = 0; x < 8; ++x) {
        const float x0 = in[x], x1 = in[8 + x], x2 = in[16 + x], x3 = in[24 + x];
        const float x4 = in[32 + x], x5 = in[40 + x], x6 = in[48 + x], x7 = in[56 + x];
        const float a = (x0 + x4) * c4;
        const float b = (x0 - x4) * c4;
        const float d = x2 * c2 + x6 * c6;
        const float e = x2 * c6 - x6 * c2;
        const float e0 = a + d, e1 = b + e, e2 = b - e, e3 = a - d;
        const float o0 = x1 * c1 + x3 * c3 + x5 * c5 + x7 * c7;
        const float o1 = x1 * c3 - x3 * c7 - x5 * c1 - x7 * c5;
        const float o2 = x1 * c5 - x3 * c1 + x5 * c7 + x7 * c3;
        const float o3 = x1 * c7 - x3 * c5 + x5 * c3 - x7 * c1;
        out[x] = e0 + o0;
        out[8 + x] = e1 + o1;
        out[16 + x] = e2 + o2;
        out[24 + x] = e3 + o3;
        out[32 + x] = e3 - o3;
        out[40 + x] = e2 - o2;
        out[48 + x] = e1 - o1;
        out[56 + x] = e0 - o0;
    }
}

void transpose(const float *in, float *out) {
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            out[x * 8 + y] = in[y * 8 + x];
        }
    }
}

void idct(const std::array<float, 64> &coefs, std::array<float, 64> &out) {
    std::array<float, 64> a;
    std::array<float, 64> b;
    idct_columns(coefs.data(), a.data());
    transpose(a.data(), b.data());
    idct_columns(b.data(), a.data());
    transpose(a.data(), out.data());
}

class GroupList {
public:
    enum Mode { GROUP_OF_FIVE, GROUP_OF_FOUR, LEAF_GROUP, COEFFICIENT };

    void push_back(int index, Mode mode) { entries_[end_++] = {index, mode}; }

    template <typename Visit>
    bool walk(BitReader &bits, Visit &&visit) {
        std::size_t at = begin_;
        while (at < end_) {
            Entry &entry = entries_[at];
            if (entry.index < 0 || !bits.bit()) {
                ++at;
                continue;
            }
            const int index = entry.index;
            switch (entry.mode) {
            case GROUP_OF_FIVE:
                entry = {index + 4, GROUP_OF_FOUR};
                if (!leaves(bits, index, visit)) {
                    return false;
                }
                break;
            case GROUP_OF_FOUR:
                entry.mode = LEAF_GROUP;
                for (int i = 1; i < 4; ++i) {
                    push_back(index + 4 * i, LEAF_GROUP);
                }
                break;
            case LEAF_GROUP:
                entry.index = -1;
                ++at;
                if (!leaves(bits, index, visit)) {
                    return false;
                }
                break;
            case COEFFICIENT:
                entry.index = -1;
                ++at;
                if (!visit(index)) {
                    return false;
                }
                break;
            }
        }
        return true;
    }

private:
    struct Entry {
        int index;
        Mode mode;
    };

    template <typename Visit>
    bool leaves(BitReader &bits, int index, Visit &&visit) {
        for (int i = index; i < index + 4; ++i) {
            if (bits.bit()) {
                entries_[--begin_] = {i, COEFFICIENT};
            } else if (!visit(i)) {
                return false;
            }
        }
        return true;
    }

    static constexpr std::size_t kFront = 64;
    std::array<Entry, kFront + 24> entries_;
    std::size_t begin_ = kFront;
    std::size_t end_ = kFront;
};

class BinkVideoDecoder final : public CodecImpl {
public:
    int init(CodecContext &avctx) override {
        if (avctx.width <= 0 || avctx.height <= 0 || avctx.width > kMaxDimension || avctx.height > kMaxDimension) {
            return ERROR_INVALIDDATA;
        }
        if ((avctx.codec_tag & 0xffffff) != ('B' | 'I' << 8 | 'K' << 16) || avctx.codec_tag >> 24 != 'i' ||
            static_cast<std::int64_t>(avctx.width) * avctx.height > kMaxPixels) {
            return ERROR_PATCHWELCOME;
        }
        for (std::size_t i = 0; i < std::min<std::size_t>(4, avctx.extradata.size()); ++i) {
            flags_ |= static_cast<std::uint32_t>(avctx.extradata[i]) << (8 * i);
        }
        avctx.pix_fmt = PixelFormat::YUV420P;
        reset_planes(avctx);
        return 0;
    }

    int decode(CodecContext &avctx, Frame &frame, int &got_frame, const Packet &pkt) override {
        got_frame = 0;
        std::size_t size = pkt.data.size();
        std::size_t start = 0;
        std::size_t length = 0;
        if (flags_ & kFlagAlpha) {
            if (!section(pkt.data, start, length)) {
                return ERROR_INVALIDDATA;
            }
            start += length;
        }
        if (!section(pkt.data, start, length)) {
            return ERROR_INVALIDDATA;
        }
        buffer_.assign(pkt.data.begin() + static_cast<std::ptrdiff_t>(start), pkt.data.end());
        size -= start;
        buffer_.resize(size + kPadding);

        bits_ = BitReader(buffer_.data() + 4, length - 4);
        if (!decode_plane(0, avctx.width, avctx.height)) {
            return ERROR_INVALIDDATA;
        }
        if (!(flags_ & kFlagGray)) {
            bits_ = BitReader(buffer_.data() + length, size - length);
            for (const std::size_t i : {2, 1}) {
                if (!decode_plane(i, (avctx.width + 1) / 2, (avctx.height + 1) / 2)) {
                    return ERROR_INVALIDDATA;
                }
            }
        }
        std::swap(current_, previous_);

        frame.width = avctx.width;
        frame.height = avctx.height;
        frame.format = static_cast<int>(avctx.pix_fmt);
        frame.key_frame = (pkt.flags & PKT_FLAG_KEY) != 0;
        const int ret = frame.get_buffer();
        if (ret < 0) {
            return ret;
        }
        for (std::size_t i = 0; i < 3; ++i) {
            const std::size_t width = static_cast<std::size_t>(frame.linesize[i]);
            const int height = i == 0 ? avctx.height : (avctx.height + 1) / 2;
            for (int y = 0; y < height; ++y) {
                std::memcpy(frame.data[i].data() + static_cast<std::size_t>(y) * width, previous_[i].at(0, y), width);
            }
        }
        got_frame = 1;
        return pkt.size();
    }

    void flush(CodecContext &avctx) override { reset_planes(avctx); }

private:
    static bool section(const std::vector<std::uint8_t> &data, std::size_t start, std::size_t &length) {
        if (data.size() - start < 4) {
            return false;
        }
        length = static_cast<std::size_t>(data[start]) | static_cast<std::size_t>(data[start + 1]) << 8 |
                 static_cast<std::size_t>(data[start + 2]) << 16 | static_cast<std::size_t>(data[start + 3]) << 24;
        return length >= 4 && length <= data.size() - start;
    }

    void reset_planes(const CodecContext &avctx) {
        for (std::size_t i = 0; i < 3; ++i) {
            const int width = i == 0 ? avctx.width : (avctx.width + 1) / 2;
            const int height = i == 0 ? avctx.height : (avctx.height + 1) / 2;
            current_[i].init((width + 7) / 8, (height + 7) / 8, i == 0 ? 16 : 128);
            previous_[i] = current_[i];
        }
    }

    bool read_types(Bundle<std::uint8_t> &bundle, const Tree &tree) {
        const std::size_t count = bundle.refill(bits_);
        std::uint8_t *out = bundle.data();
        if (count == 0) {
            return true;
        }
        if (bits_.bit()) {
            const std::uint32_t value = bits_.get(4);
            std::fill_n(out, count, static_cast<std::uint8_t>(value));
            return value < BLOCK_TYPES;
        }
        std::uint8_t last = 0;
        for (std::size_t i = 0; i < count;) {
            const int value = tree.decode(bits_);
            if (value >= 12) {
                const std::size_t run = static_cast<std::size_t>(kTypeRuns[value - 12]);
                if (run > count - i) {
                    return false;
                }
                std::fill_n(out + i, run, last);
                i += run;
            } else if (value < BLOCK_TYPES) {
                out[i++] = last = static_cast<std::uint8_t>(value);
            } else {
                return false;
            }
        }
        return true;
    }

    std::uint8_t read_color() {
        last_high_ = color_high_[last_high_].decode(bits_);
        return static_cast<std::uint8_t>(last_high_ << 4 | color_low_.decode(bits_));
    }

    void read_colors() {
        const std::size_t count = colors_.refill(bits_);
        if (count == 0) {
            return;
        }
        if (bits_.bit()) {
            std::fill_n(colors_.data(), count, read_color());
            return;
        }
        std::uint8_t *out = colors_.data();
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = read_color();
        }
    }

    void read_patterns() {
        const std::size_t count = patterns_.refill(bits_);
        std::uint8_t *out = patterns_.data();
        for (std::size_t i = 0; i < count; ++i) {
            const int low = pattern_tree_.decode(bits_);
            out[i] = static_cast<std::uint8_t>(low | pattern_tree_.decode(bits_) << 4);
        }
    }

    void read_motion(Bundle<std::int8_t> &bundle, const Tree &tree) {
        const std::size_t count = bundle.refill(bits_);
        if (count == 0) {
            return;
        }
        std::int8_t *out = bundle.data();
        if (bits_.bit()) {
            std::fill_n(out, count, static_cast<std::int8_t>(bits_.apply_sign(static_cast<int>(bits_.get(4)))));
            return;
        }
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = static_cast<std::int8_t>(bits_.apply_sign(tree.decode(bits_)));
        }
    }

    void read_runs() {
        const std::size_t count = runs_.refill(bits_);
        if (count == 0) {
            return;
        }
        std::uint8_t *out = runs_.data();
        if (bits_.bit()) {
            std::fill_n(out, count, static_cast<std::uint8_t>(bits_.get(4)));
            return;
        }
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = static_cast<std::uint8_t>(run_tree_.decode(bits_));
        }
    }

    void read_dc(Bundle<std::int32_t> &bundle, bool has_sign) {
        const std::size_t count = bundle.refill(bits_);
        if (count == 0) {
            return;
        }
        std::int32_t *out = bundle.data();
        std::int32_t value = static_cast<std::int32_t>(bits_.get(has_sign ? 10 : 11));
        if (has_sign) {
            value = bits_.apply_sign(value);
        }
        out[0] = value;
        for (std::size_t start = 1; start < count; start += 8) {
            const std::size_t end = std::min(count, start + 8);
            const int width = static_cast<int>(bits_.get(4));
            for (std::size_t i = start; i < end; ++i) {
                if (width != 0) {
                    value += bits_.apply_sign(static_cast<int>(bits_.get(width)));
                }
                out[i] = value;
            }
        }
    }

    bool decode_plane(std::size_t index, int width, int height) {
        Plane &cur = current_[index];
        const Plane &ref = previous_[index];
        const int blocks_wide = (width + 7) / 8;
        const int blocks_high = (height + 7) / 8;

        types_.reset(blocks_wide + 511);
        sub_types_.reset(blocks_wide + 511);
        colors_.reset(blocks_wide * 64 + 511);
        patterns_.reset(blocks_wide * 8 + 511);
        motion_x_.reset(blocks_wide + 511);
        motion_y_.reset(blocks_wide + 511);
        intra_dc_.reset(blocks_wide + 511);
        inter_dc_.reset(blocks_wide + 511);
        runs_.reset(blocks_wide * 48 + 511);
        last_high_ = 0;

        bool valid = type_tree_.read(bits_) && sub_type_tree_.read(bits_);
        for (Tree &tree : color_high_) {
            valid = valid && tree.read(bits_);
        }
        valid = valid && color_low_.read(bits_) && pattern_tree_.read(bits_) && motion_x_tree_.read(bits_) &&
                motion_y_tree_.read(bits_) && run_tree_.read(bits_);
        if (!valid) {
            return false;
        }

        for (int by = 0; by < blocks_high; ++by) {
            if (!read_types(types_, type_tree_) || !read_types(sub_types_, sub_type_tree_)) {
                return false;
            }
            read_colors();
            read_patterns();
            read_motion(motion_x_, motion_x_tree_);
            read_motion(motion_y_, motion_y_tree_);
            read_dc(intra_dc_, false);
            read_dc(inter_dc_, true);
            read_runs();
            if (bits_.overrun()) {
                return false;
            }
            for (int bx = 0; bx < blocks_wide; ++bx) {
                if (!types_.has(1)) {
                    return false;
                }
                const int type = types_.take();
                if (type != BLOCK_SCALED) {
                    if (!decode_block(type, cur, ref, bx * 8, by * 8)) {
                        return false;
                    }
                    continue;
                }
                if (bx & 1) {
                    return false;
                }
                if (!(by & 1) && !decode_scaled(cur, bx * 8, by * 8)) {
                    return false;
                }
                ++bx;
            }
            if (bits_.overrun()) {
                return false;
            }
        }
        bits_.align();
        return !bits_.overrun();
    }

    bool decode_scaled(Plane &cur, int x, int y) {
        if (!sub_types_.has(1)) {
            return false;
        }
        std::uint8_t block[64];
        if (!decode_pixels(sub_types_.take(), block, 8)) {
            return false;
        }
        for (int row = 0; row < 8; ++row) {
            std::uint8_t *out = cur.at(x, y + 2 * row);
            for (int i = 0; i < 8; ++i) {
                out[2 * i] = out[2 * i + 1] = block[row * 8 + i];
            }
            std::memcpy(out + cur.stride, out, 16);
        }
        return true;
    }

    bool predict(Plane &cur, const Plane &ref, int x, int y) {
        if (!motion_x_.has(1) || !motion_y_.has(1)) {
            return false;
        }
        const int from_x = x + motion_x_.take();
        const int from_y = y + motion_y_.take();
        if (from_x < 0 || from_y < 0 || from_x + 8 > ref.width || from_y + 8 > ref.height) {
            return false;
        }
        copy_block(cur.at(x, y), ref.at(from_x, from_y), cur.stride);
        return true;
    }

    bool decode_block(int type, Plane &cur, const Plane &ref, int x, int y) {
        std::uint8_t *dst = cur.at(x, y);
        switch (type) {
        case BLOCK_SKIP:
            copy_block(dst, ref.at(x, y), cur.stride);
            return true;
        case BLOCK_MOTION:
            return predict(cur, ref, x, y);
        case BLOCK_RESIDUE:
            if (!predict(cur, ref, x, y)) {
                return false;
            }
            add_residue(dst, cur.stride);
            return true;
        case BLOCK_INTER:
            if (!predict(cur, ref, x, y) || !inter_dc_.has(1)) {
                return false;
            }
            read_transform(inter_dc_.take(), kInterQuantisers);
            for (int row = 0; row < 8; ++row, dst += cur.stride) {
                for (int i = 0; i < 8; ++i) {
                    dst[i] = wrap_pixel(static_cast<float>(dst[i]) + samples_[static_cast<std::size_t>(row * 8 + i)]);
                }
            }
            return true;
        default:
            return decode_pixels(type, dst, cur.stride);
        }
    }

    bool decode_pixels(int type, std::uint8_t *dst, int stride) {
        switch (type) {
        case BLOCK_RUN:
            return decode_runs(dst, stride);
        case BLOCK_INTRA:
            if (!intra_dc_.has(1)) {
                return false;
            }
            read_transform(intra_dc_.take(), kIntraQuantisers);
            for (int row = 0; row < 8; ++row, dst += stride) {
                for (int i = 0; i < 8; ++i) {
                    dst[i] = to_pixel(samples_[static_cast<std::size_t>(row * 8 + i)]);
                }
            }
            return true;
        case BLOCK_FILL: {
            if (!colors_.has(1)) {
                return false;
            }
            const std::uint8_t color = colors_.take();
            for (int row = 0; row < 8; ++row, dst += stride) {
                std::memset(dst, color, 8);
            }
            return true;
        }
        case BLOCK_PATTERN: {
            if (!colors_.has(2) || !patterns_.has(8)) {
                return false;
            }
            const std::uint8_t *colors = colors_.take(2);
            const std::uint8_t *patterns = patterns_.take(8);
            for (int row = 0; row < 8; ++row, dst += stride) {
                for (int i = 0; i < 8; ++i) {
                    dst[i] = colors[patterns[row] >> i & 1];
                }
            }
            return true;
        }
        case BLOCK_RAW: {
            if (!colors_.has(64)) {
                return false;
            }
            const std::uint8_t *colors = colors_.take(64);
            for (int row = 0; row < 8; ++row, dst += stride) {
                std::memcpy(dst, colors + row * 8, 8);
            }
            return true;
        }
        default:
            return false;
        }
    }

    bool decode_runs(std::uint8_t *dst, int stride) {
        const std::array<std::uint8_t, 64> &order = binkvideo::kRunOrders[bits_.get(4)];
        const auto put = [&](std::size_t i, std::uint8_t color) { dst[(order[i] >> 3) * stride + (order[i] & 7)] = color; };
        std::size_t i = 0;
        while (i < 63) {
            if (!runs_.has(1)) {
                return false;
            }
            const std::size_t run = static_cast<std::size_t>(runs_.take()) + 1;
            const bool repeat = bits_.bit();
            if (run > 64 - i || !colors_.has(repeat ? 1 : run)) {
                return false;
            }
            const std::uint8_t *colors = colors_.take(repeat ? 1 : run);
            for (std::size_t k = 0; k < run; ++k) {
                put(i++, colors[repeat ? 0 : k]);
            }
        }
        if (i == 63) {
            if (!colors_.has(1)) {
                return false;
            }
            put(63, colors_.take());
        }
        return true;
    }

    void read_transform(std::int32_t dc, const QuantiserTable &quantisers) {
        GroupList list;
        list.push_back(4, GroupList::GROUP_OF_FIVE);
        list.push_back(24, GroupList::GROUP_OF_FIVE);
        list.push_back(44, GroupList::GROUP_OF_FIVE);
        list.push_back(1, GroupList::COEFFICIENT);
        list.push_back(2, GroupList::COEFFICIENT);
        list.push_back(3, GroupList::COEFFICIENT);
        std::array<std::pair<int, int>, 64> levels;
        std::size_t count = 0;
        for (int plane = static_cast<int>(bits_.get(4)) - 1; plane >= 0; --plane) {
            list.walk(bits_, [&](int index) {
                const int level = 1 << plane | static_cast<int>(bits_.get(plane));
                levels[count++] = {index, bits_.bit() ? -level : level};
                return true;
            });
        }
        const std::uint32_t quantiser = bits_.get(4);
        const std::array<float, 64> &steps = quantisers[quantiser];
        const float first = static_cast<float>(dc) * steps[0];
        if (count == 0) {
            samples_.fill(first / 8.0f);
            return;
        }
        std::array<float, 64> coefs{};
        coefs[0] = first;
        for (std::size_t i = 0; i < count; ++i) {
            const auto [index, level] = levels[i];
            const std::size_t at = static_cast<std::size_t>(index);
            coefs[binkvideo::kScan[at]] = static_cast<float>(level) * steps[at];
        }
        idct(coefs, samples_);
    }

    void add_residue(std::uint8_t *dst, int stride) {
        GroupList list;
        list.push_back(4, GroupList::GROUP_OF_FIVE);
        list.push_back(24, GroupList::GROUP_OF_FIVE);
        list.push_back(44, GroupList::GROUP_OF_FIVE);
        list.push_back(0, GroupList::LEAF_GROUP);
        std::array<int, 64> values{};
        std::array<std::uint8_t, 64> found;
        std::size_t count = 0;
        int masks = static_cast<int>(bits_.get(7));
        for (int mask = 1 << bits_.get(3); mask > 0 && masks >= 0; mask >>= 1) {
            const std::size_t known = count;
            for (std::size_t i = 0; i < known && masks >= 0; ++i) {
                if (bits_.bit()) {
                    int &value = values[found[i]];
                    value += value < 0 ? -mask : mask;
                    --masks;
                }
            }
            if (masks < 0) {
                break;
            }
            list.walk(bits_, [&](int index) {
                found[count++] = static_cast<std::uint8_t>(index);
                values[static_cast<std::size_t>(index)] = bits_.bit() ? -mask : mask;
                return --masks >= 0;
            });
        }
        for (std::size_t i = 0; i < count; ++i) {
            const int position = binkvideo::kScan[found[i]];
            std::uint8_t &pixel = dst[(position >> 3) * stride + (position & 7)];
            pixel = static_cast<std::uint8_t>((pixel + values[found[i]]) & 255);
        }
    }

    std::uint32_t flags_ = 0;
    std::vector<std::uint8_t> buffer_;
    BitReader bits_;
    std::array<Plane, 3> current_;
    std::array<Plane, 3> previous_;

    Tree type_tree_;
    Tree sub_type_tree_;
    std::array<Tree, 16> color_high_;
    Tree color_low_;
    Tree pattern_tree_;
    Tree motion_x_tree_;
    Tree motion_y_tree_;
    Tree run_tree_;
    int last_high_ = 0;

    Bundle<std::uint8_t> types_;
    Bundle<std::uint8_t> sub_types_;
    Bundle<std::uint8_t> colors_;
    Bundle<std::uint8_t> patterns_;
    Bundle<std::int8_t> motion_x_;
    Bundle<std::int8_t> motion_y_;
    Bundle<std::int32_t> intra_dc_;
    Bundle<std::int32_t> inter_dc_;
    Bundle<std::uint8_t> runs_;

    std::array<float, 64> samples_{};
};

const CodecRegistrar registrar{Codec{"binkvideo", "Bink video", MediaType::VIDEO, CodecID::BINKVIDEO, CODEC_CAP_DR1,
                                     [] { return std::make_unique<BinkVideoDecoder>(); }}};

}

}
