#include "libnxcodec/nxcodec.hpp"
#include "libnxformat/nxformat.hpp"
#include "libnxutil/error.hpp"
#include "libnxutil/plugin.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <numbers>
#include <random>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

class BitWriter {
public:
    void put(std::uint32_t value, int count) {
        for (int i = 0; i < count; ++i) {
            if (used_ % 8 == 0) {
                bytes_.push_back(0);
            }
            bytes_.back() = static_cast<std::uint8_t>(bytes_.back() | (i < 32 ? value >> i & 1 : 0) << (used_ % 8));
            ++used_;
        }
    }

    void put_signed(int value, int count) {
        put(static_cast<std::uint32_t>(std::abs(value)), count);
        if (value != 0) {
            put(value < 0, 1);
        }
    }

    void append(const BitWriter &other) {
        for (std::size_t i = 0; i < other.used_; ++i) {
            put(other.bytes_[i / 8] >> (i % 8) & 1, 1);
        }
    }

    void align() {
        while (used_ % 32 != 0) {
            put(0, 1);
        }
    }

    const std::vector<std::uint8_t> &bytes() const { return bytes_; }

private:
    std::vector<std::uint8_t> bytes_;
    std::size_t used_ = 0;
};

enum { TYPES, SUB_TYPES, COLORS, PATTERNS, MOTION_X, MOTION_Y, INTRA_DC, INTER_DC, RUNS, BUNDLES };

class PlaneWriter {
public:
    PlaneWriter(int blocks_wide, int blocks_high) : wide_(blocks_wide), rows_(static_cast<std::size_t>(blocks_high)) {}

    void value(std::size_t row, int bundle, int v) {
        values_[static_cast<std::size_t>(bundle)].push_back(v);
        ++rows_[row].used[static_cast<std::size_t>(bundle)];
    }

    BitWriter &bits(std::size_t row) { return rows_[row].bits; }

    void fill_rest(int color) {
        for (std::size_t row = 0; row < rows_.size(); ++row) {
            while (rows_[row].used[TYPES] < static_cast<std::size_t>(wide_)) {
                value(row, TYPES, 6);
                value(row, COLORS, color);
            }
        }
    }

    void write(BitWriter &out) const {
        out.put(0, 23 * 4);
        std::array<std::size_t, BUNDLES> consumed{};
        std::array<bool, BUNDLES> ended{};
        for (std::size_t row = 0; row < rows_.size(); ++row) {
            for (std::size_t b = 0; b < BUNDLES; ++b) {
                if (ended[b] || (row > 0 && consumed[b] < values_[b].size())) {
                    continue;
                }
                const std::size_t count = row == 0 ? values_[b].size() : 0;
                out.put(static_cast<std::uint32_t>(count), count_bits(static_cast<int>(b)));
                ended[b] = count == 0;
                if (count != 0) {
                    write_values(out, static_cast<int>(b));
                }
            }
            for (std::size_t b = 0; b < BUNDLES; ++b) {
                consumed[b] += rows_[row].used[b];
            }
            out.append(rows_[row].bits);
        }
        out.align();
    }

private:
    struct Row {
        std::array<std::size_t, BUNDLES> used{};
        BitWriter bits;
    };

    int count_bits(int bundle) const {
        const int scale = bundle == COLORS ? 64 : bundle == PATTERNS ? 8 : bundle == RUNS ? 48 : 1;
        return std::bit_width(static_cast<unsigned>(wide_ * scale + 511));
    }

    void write_values(BitWriter &out, int bundle) const {
        const std::vector<int> &values = values_[static_cast<std::size_t>(bundle)];
        if (bundle == INTRA_DC || bundle == INTER_DC) {
            if (bundle == INTRA_DC) {
                out.put(static_cast<std::uint32_t>(values[0]), 11);
            } else {
                out.put_signed(values[0], 10);
            }
            for (std::size_t i = 1; i < values.size(); ++i) {
                if (i % 8 == 1) {
                    out.put(11, 4);
                }
                out.put_signed(values[i] - values[i - 1], 11);
            }
            return;
        }
        if (bundle != PATTERNS) {
            out.put(0, 1);
        }
        for (const int v : values) {
            if (bundle == COLORS) {
                out.put(static_cast<std::uint32_t>(v >> 4), 4);
                out.put(static_cast<std::uint32_t>(v & 15), 4);
            } else if (bundle == PATTERNS) {
                out.put(static_cast<std::uint32_t>(v), 8);
            } else if (bundle == MOTION_X || bundle == MOTION_Y) {
                out.put_signed(v, 4);
            } else {
                out.put(static_cast<std::uint32_t>(v), 4);
            }
        }
    }

    int wide_;
    std::vector<Row> rows_;
    std::array<std::vector<int>, BUNDLES> values_;
};

constexpr int kWidth = 64;
constexpr int kHeight = 16;
constexpr int kFrames = 3;
constexpr int kRate = 22050;
constexpr int kAudioBlock = 960;
constexpr int kLastSamples = 1000;

void put32(std::vector<std::uint8_t> &out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}

std::vector<std::uint8_t> video_packet(const PlaneWriter &luma) {
    BitWriter y;
    luma.write(y);
    BitWriter c;
    for (const int color : {100, 200}) {
        PlaneWriter plane(kWidth / 16, kHeight / 16);
        plane.fill_rest(color);
        plane.write(c);
    }
    std::vector<std::uint8_t> out;
    put32(out, static_cast<std::uint32_t>(y.bytes().size() + 4));
    out.insert(out.end(), y.bytes().begin(), y.bytes().end());
    out.insert(out.end(), c.bytes().begin(), c.bytes().end());
    return out;
}

std::vector<std::uint8_t> first_video() {
    PlaneWriter p(kWidth / 8, kHeight / 8);
    p.value(0, TYPES, 6);
    p.value(0, COLORS, 50);
    p.value(0, TYPES, 8);
    p.value(0, COLORS, 30);
    p.value(0, COLORS, 90);
    for (int i = 0; i < 8; ++i) {
        p.value(0, PATTERNS, 1 << i);
    }
    p.value(0, TYPES, 9);
    for (int i = 0; i < 64; ++i) {
        p.value(0, COLORS, 64 + i);
    }
    p.value(0, TYPES, 5);
    p.value(0, INTRA_DC, 960);
    p.bits(0).put(0, 4);
    p.bits(0).put(0, 4);
    p.value(0, TYPES, 5);
    p.value(0, INTRA_DC, 800);
    p.bits(0).put(7, 4);
    for (int plane = 6; plane > 0; --plane) {
        if (plane == 6) {
            p.bits(0).put(0, 3);
            p.bits(0).put(1, 1);
            p.bits(0).put(0, 6);
            p.bits(0).put(0, 1);
            p.bits(0).put(0, 2);
        } else {
            p.bits(0).put(0, 5);
        }
    }
    p.bits(0).put(0, 5);
    p.bits(0).put(0, 4);
    p.value(0, TYPES, 3);
    p.bits(0).put(7, 4);
    for (int i = 0; i < 4; ++i) {
        p.value(0, RUNS, 15);
        p.bits(0).put(i % 2, 1);
        for (int k = 0; k < (i % 2 ? 1 : 16); ++k) {
            p.value(0, COLORS, 16 * i + k);
        }
    }
    p.fill_rest(70);
    return video_packet(p);
}

std::vector<std::uint8_t> second_video() {
    PlaneWriter p(kWidth / 8, kHeight / 8);
    p.value(0, TYPES, 2);
    p.value(0, MOTION_X, 15);
    p.value(0, MOTION_Y, 0);
    p.value(0, TYPES, 0);
    p.value(0, TYPES, 4);
    p.value(0, MOTION_X, 8);
    p.value(0, MOTION_Y, 0);
    p.bits(0).put(1, 7);
    p.bits(0).put(3, 3);
    p.bits(0).put(0, 3);
    p.bits(0).put(1, 1);
    p.bits(0).put(0, 1);
    p.bits(0).put(0, 1);
    p.bits(0).put(0, 1);
    p.bits(0).put(1, 1);
    p.value(0, TYPES, 7);
    p.value(0, MOTION_X, 0);
    p.value(0, MOTION_Y, 8);
    p.value(0, INTER_DC, -80);
    p.bits(0).put(0, 4);
    p.bits(0).put(3, 4);
    p.value(0, TYPES, 7);
    p.value(0, MOTION_X, 0);
    p.value(0, MOTION_Y, 8);
    p.value(0, INTER_DC, -480);
    p.bits(0).put(0, 4);
    p.bits(0).put(3, 4);
    p.fill_rest(71);
    return video_packet(p);
}

std::vector<std::uint8_t> third_video() {
    PlaneWriter p(kWidth / 8, kHeight / 8);
    for (std::size_t row = 0; row < 2; ++row) {
        for (int i = 0; i < kWidth / 16; ++i) {
            p.value(row, TYPES, 1);
        }
    }
    p.value(0, SUB_TYPES, 9);
    for (int i = 0; i < 64; ++i) {
        p.value(0, COLORS, 2 * i);
    }
    for (int i = 1; i < kWidth / 16; ++i) {
        p.value(0, SUB_TYPES, 6);
        p.value(0, COLORS, 20 * i);
    }
    return video_packet(p);
}

std::vector<std::uint8_t> audio_packet(bool dct, int samples) {
    BitWriter bits;
    for (int block = 0; block < 2; ++block) {
        if (dct) {
            bits.put(0, 2);
        }
        bits.put(19, 5);
        bits.put(1u << 22, 23);
        bits.put(0, 1);
        bits.put(0, 29);
        for (int band = 0; band < 23; ++band) {
            bits.put(60, 8);
        }
        bits.put(0, 1);
        bits.put(1, 4);
        bits.put(1, 1);
        bits.put(0, 1);
        bits.put(0, 7);
        for (int i = 0; i < 2; ++i) {
            bits.put(1, 1);
            bits.put(15, 4);
            bits.put(0, 4);
        }
        bits.align();
    }
    std::vector<std::uint8_t> out;
    put32(out, static_cast<std::uint32_t>(samples) * 2);
    out.insert(out.end(), bits.bytes().begin(), bits.bytes().end());
    return out;
}

std::vector<std::uint8_t> movie(bool dct) {
    const std::array<std::vector<std::uint8_t>, kFrames> videos = {first_video(), second_video(), third_video()};
    std::vector<std::uint8_t> body;
    std::vector<std::uint32_t> offsets;
    const std::uint32_t start = 44 + 12 + (kFrames + 1) * 4;
    for (const auto &video : videos) {
        const std::vector<std::uint8_t> audio = audio_packet(dct, &video == &videos.back() ? kLastSamples : 2 * kAudioBlock);
        offsets.push_back(start + static_cast<std::uint32_t>(body.size()));
        put32(body, static_cast<std::uint32_t>(audio.size()));
        body.insert(body.end(), audio.begin(), audio.end());
        body.insert(body.end(), video.begin(), video.end());
    }
    offsets.push_back(start + static_cast<std::uint32_t>(body.size()));
    std::vector<std::uint8_t> out = {'B', 'I', 'K', 'i'};
    for (const std::uint32_t v : {offsets.back() - 8, std::uint32_t{kFrames}, std::uint32_t{4096}, std::uint32_t{kFrames},
                                  std::uint32_t{kWidth}, std::uint32_t{kHeight}, 25u, 1u, 0u, 1u, 0u}) {
        put32(out, v);
    }
    put32(out, kRate | (dct ? 1u << 28 : 0u));
    put32(out, 5);
    for (std::size_t i = 0; i < offsets.size(); ++i) {
        put32(out, offsets[i] | (i == 0 || i == 2 ? 1u : 0u));
    }
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

struct Decoded {
    std::vector<nx::Frame> video;
    std::vector<nx::Frame> audio;
    int errors = 0;
};

Decoded decode(nx::FormatContext &fmt) {
    Decoded result;
    std::vector<std::unique_ptr<nx::CodecContext>> decoders;
    for (const auto &st : fmt.streams) {
        auto ctx = nx::CodecContext::alloc_context3(nx::find_decoder(st->codecpar.codec_id));
        nx::parameters_to_context(*ctx, st->codecpar);
        ctx->pkt_timebase = st->time_base;
        if (ctx->open2() < 0) {
            ctx.reset();
            ++result.errors;
        }
        decoders.push_back(std::move(ctx));
    }
    nx::Packet pkt;
    while (fmt.read_frame(pkt) >= 0) {
        auto &ctx = decoders[static_cast<std::size_t>(pkt.stream_index)];
        if (!ctx) {
            continue;
        }
        nx::Frame frame;
        if (ctx->send_packet(&pkt) < 0 || ctx->receive_frame(frame) < 0) {
            ++result.errors;
            continue;
        }
        (pkt.stream_index == 0 ? result.video : result.audio).push_back(std::move(frame));
    }
    return result;
}

std::unique_ptr<nx::FormatContext> open(std::vector<std::uint8_t> bytes) {
    std::unique_ptr<nx::FormatContext> fmt;
    nx::FormatContext::open_input(fmt, nx::IOContext::from_memory(std::move(bytes), "test.bik"));
    return fmt;
}

int pixel(const nx::Frame &frame, int x, int y) {
    return frame.data[0][static_cast<std::size_t>(y * frame.linesize[0] + x)];
}

bool block_is(const nx::Frame &frame, int left, int top, int size, const std::function<int(int, int)> &expected) {
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            if (pixel(frame, left + x, top + y) != expected(x, y)) {
                return false;
            }
        }
    }
    return true;
}

void test_video(const std::vector<nx::Frame> &video) {
    check(video.size() == kFrames, "every picture decodes");
    if (video.size() != kFrames) {
        return;
    }
    for (int i = 0; i < kFrames; ++i) {
        const nx::Frame &f = video[static_cast<std::size_t>(i)];
        check(f.width == kWidth && f.height == kHeight && f.pts == i && f.key_frame == (i != 1), "picture has its size and time");
        check(f.data[1][0] == 200 && f.data[2][0] == 100, "chroma planes are in order");
    }
    const auto pattern = [](int x, int y) { return x == y ? 90 : 30; };
    const auto raw = [](int x, int y) { return 64 + y * 8 + x; };
    const auto runs = [](int x, int y) { return 32 * (y / 4) + (y % 4 < 2 ? (y % 2 ? 15 - x : x) : 16); };

    const nx::Frame &first = video[0];
    check(block_is(first, 0, 0, 8, [](int, int) { return 50; }), "fill block");
    check(block_is(first, 8, 0, 8, pattern), "pattern block");
    check(block_is(first, 16, 0, 8, raw), "raw block");
    check(block_is(first, 24, 0, 8, [](int, int) { return 120; }), "transform block with a mean only");
    check(block_is(first, 32, 0, 8, [](int x, int) {
              return static_cast<int>(std::lround(100.0 + 64.0 * 0.5 * std::sqrt(0.125) * std::cos((2 * x + 1) * std::numbers::pi / 16)));
          }),
          "transform block with one coefficient");
    check(block_is(first, 40, 0, 8, runs), "run block");
    check(block_is(first, 48, 0, 8, [](int, int) { return 70; }), "filled rest");

    const nx::Frame &second = video[1];
    check(block_is(second, 0, 0, 8, [&](int x, int y) { return x == 0 ? pattern(7, y) : raw(x - 1, y); }), "motion block");
    check(block_is(second, 8, 0, 8, pattern), "skipped block");
    check(block_is(second, 16, 0, 8, [](int x, int y) { return y == 0 && x == 0 ? 128 : y == 0 && x == 1 ? 112 : 120; }),
          "motion block with residue");
    check(block_is(second, 24, 0, 8, [](int, int) { return 50; }), "motion block with transform");
    check(block_is(second, 32, 0, 8, [](int, int) { return 206; }), "motion block that wraps around");

    const nx::Frame &third = video[2];
    check(block_is(third, 0, 0, 16, [](int x, int y) { return 2 * ((y / 2) * 8 + x / 2); }), "doubled raw block");
    check(block_is(third, 16, 0, 16, [](int, int) { return 20; }), "doubled fill block");
}

void test_audio(const std::vector<nx::Frame> &audio, bool dct) {
    check(audio.size() == kFrames, "every sound packet decodes");
    if (audio.size() != kFrames) {
        return;
    }
    const double size = 1024.0;
    const double mean = 262144.0 / std::sqrt(size) / 32768.0 * (dct ? 2.0 : 1.0);
    const double level = std::pow(10.0, 60 * 0.0664) * 2.0 / std::sqrt(size) / 32768.0;
    for (std::size_t i = 0; i < audio.size(); ++i) {
        const nx::Frame &f = audio[i];
        check(f.nb_samples == (i + 1 < audio.size() ? 2 * kAudioBlock : kLastSamples) && f.pts == static_cast<std::int64_t>(i) * 2 * kAudioBlock, "sound has its length and time");
        check(f.sample_rate == kRate && f.ch_layout.nb_channels == 1, "sound has its rate and channels");
    }
    double worst = 0.0;
    for (int n = 64; n < kAudioBlock; ++n) {
        float sample = 0.0f;
        std::memcpy(&sample, audio[0].data[0].data() + static_cast<std::size_t>(n) * sizeof sample, sizeof sample);
        const double angle = dct ? std::numbers::pi * 2 * (2 * n + 1) / (2 * size) : 2 * std::numbers::pi * n / size;
        worst = std::max(worst, std::abs(sample - mean - level * std::cos(angle)));
    }
    check(worst < 1e-4, dct ? "cosine transform" : "real Fourier transform");
}

void test_seek(const std::vector<std::uint8_t> &bytes, const nx::Frame &expected) {
    auto fmt = open(bytes);
    if (!fmt) {
        return;
    }
    check(fmt->seek_frame(-1, 90000, nx::SEEK_FLAG_BACKWARD) >= 0, "seek works");
    const Decoded decoded = decode(*fmt);
    check(decoded.errors == 0 && decoded.video.size() == 1, "seek lands on the key frame");
    if (decoded.video.size() == 1) {
        check(decoded.video[0].pts == 2 && decoded.video[0].data[0] == expected.data[0], "picture after a seek is the same");
    }
    check(!decoded.audio.empty() && decoded.audio[0].pts <= kRate * 2 / 25, "sound after a seek starts with the picture");
    check(fmt->seek_frame(0, 1, nx::SEEK_FLAG_BACKWARD) >= 0, "seek back works");
    check(decode(*fmt).video.size() == kFrames, "seek back reaches the first key frame");
}

void test_damage(const std::vector<std::uint8_t> &bytes) {
    std::mt19937 random(1);
    for (int i = 0; i < 4000; ++i) {
        std::vector<std::uint8_t> damaged = bytes;
        const std::size_t from = i % 4 == 0 ? 0 : 72;
        for (int k = 0; k <= i % 5; ++k) {
            damaged[from + random() % (damaged.size() - from)] = static_cast<std::uint8_t>(random());
        }
        if (i % 7 == 0) {
            damaged.resize(random() % damaged.size());
        }
        if (auto fmt = open(std::move(damaged))) {
            if (fmt->streams[0]->codecpar.width <= 1024 && fmt->streams[0]->codecpar.height <= 1024) {
                decode(*fmt);
            }
            fmt->seek_frame(-1, 80000, 0);
            nx::Packet pkt;
            fmt->read_frame(pkt);
        }
    }
}

}

int main() {
    nx::load_plugins(NXMPEG_PLUGIN_DIR);
    for (const bool dct : {false, true}) {
        const std::vector<std::uint8_t> bytes = movie(dct);
        auto fmt = open(bytes);
        check(fmt != nullptr, "movie opens");
        if (!fmt) {
            continue;
        }
        check(fmt->iformat->name == "bink" && fmt->streams.size() == 2, "movie has its streams");
        check(fmt->streams[1]->codecpar.codec_id == (dct ? nx::CodecID::BINKAUDIO_DCT : nx::CodecID::BINKAUDIO_RDFT), "sound kind");
        check(fmt->duration == 120000, "movie has its length");
        const Decoded decoded = decode(*fmt);
        check(decoded.errors == 0, "movie decodes without errors");
        test_video(decoded.video);
        test_audio(decoded.audio, dct);
        if (decoded.video.size() == kFrames) {
            test_seek(bytes, decoded.video[2]);
        }
        test_damage(bytes);
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("bink_tests: all checks passed\n");
    return 0;
}
