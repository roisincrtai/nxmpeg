#include "libnxcodec/nxcodec.hpp"
#include "libnxformat/nxformat.hpp"
#include "libnxutil/dict.hpp"
#include "libnxutil/error.hpp"
#include "libnxutil/plugin.hpp"

#include <array>
#include <ctime>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

const char *const kBank = "/System/Library/Components/CoreAudio.component/Contents/Resources/gs_instruments.dls";

std::uint64_t fnv(std::uint64_t hash, const void *data, std::size_t size) {
    const auto *bytes = static_cast<const std::uint8_t *>(data);
    for (std::size_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= 0x100000001b3ull;
    }
    return hash;
}

constexpr std::uint64_t kStart = 0xcbf29ce484222325ull;

class Tune {
public:
    explicit Tune(std::uint32_t seed) : seed_(seed) {}

    std::uint32_t next(std::uint32_t below) {
        seed_ = seed_ * 1664525u + 1013904223u;
        return (seed_ >> 8) % below;
    }

    void event(std::uint32_t delta, std::initializer_list<std::uint8_t> bytes) {
        std::uint8_t vlq[4];
        int count = 0;
        vlq[count++] = static_cast<std::uint8_t>(delta & 0x7f);
        while ((delta >>= 7) != 0) vlq[count++] = static_cast<std::uint8_t>(0x80 | (delta & 0x7f));
        while (count > 0) track_.push_back(vlq[--count]);
        track_.insert(track_.end(), bytes);
    }

    std::vector<std::uint8_t> file() {
        event(0, {0xff, 0x2f, 0x00});
        std::vector<std::uint8_t> b = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96, 'M', 'T', 'r', 'k'};
        const auto size = static_cast<std::uint32_t>(track_.size());
        for (int shift = 24; shift >= 0; shift -= 8) b.push_back(static_cast<std::uint8_t>(size >> shift));
        b.insert(b.end(), track_.begin(), track_.end());
        return b;
    }

private:
    std::uint32_t seed_;
    std::vector<std::uint8_t> track_;
};

std::vector<std::uint8_t> busy_tune(std::uint32_t seed, int beats, int density, bool rests) {
    Tune t(seed);
    for (std::uint8_t ch = 0; ch < 16; ++ch) {
        if (ch == 9) continue;
        t.event(0, {static_cast<std::uint8_t>(0xc0 | ch), static_cast<std::uint8_t>(t.next(128))});
        t.event(0, {static_cast<std::uint8_t>(0xb0 | ch), 7, static_cast<std::uint8_t>(60 + t.next(68))});
        t.event(0, {static_cast<std::uint8_t>(0xb0 | ch), 10, static_cast<std::uint8_t>(t.next(128))});
        t.event(0, {static_cast<std::uint8_t>(0xb0 | ch), 91, static_cast<std::uint8_t>(t.next(128))});
        t.event(0, {static_cast<std::uint8_t>(0xb0 | ch), 93, static_cast<std::uint8_t>(ch % 3 == 0 ? t.next(100) : 0)});
        t.event(0, {static_cast<std::uint8_t>(0xb0 | ch), 101, 0});
        t.event(0, {static_cast<std::uint8_t>(0xb0 | ch), 100, 0});
        t.event(0, {static_cast<std::uint8_t>(0xb0 | ch), 6, static_cast<std::uint8_t>(2 + t.next(10))});
    }
    std::vector<std::array<std::uint8_t, 2>> sounding;
    for (int beat = 0; beat < beats; ++beat) {
        if (rests && beat % 16 >= 12) {
            for (const auto &[ch, note] : sounding) t.event(0, {static_cast<std::uint8_t>(0x80 | ch), note, 0});
            sounding.clear();
            t.event(96, {0xb0, 64, 0});
            continue;
        }
        std::uint32_t delta = 0;
        for (int n = 0; n < density; ++n) {
            const auto ch = static_cast<std::uint8_t>(t.next(16));
            const auto note = static_cast<std::uint8_t>(ch == 9 ? 35 + t.next(47) : 36 + t.next(60));
            t.event(delta, {static_cast<std::uint8_t>(0x90 | ch), note, static_cast<std::uint8_t>(30 + t.next(98))});
            sounding.push_back({ch, note});
            delta = t.next(4);
        }
        const auto ch = static_cast<std::uint8_t>(t.next(16));
        switch (t.next(6)) {
        case 0: t.event(0, {static_cast<std::uint8_t>(0xe0 | ch), static_cast<std::uint8_t>(t.next(128)), static_cast<std::uint8_t>(t.next(128))}); break;
        case 1: t.event(0, {static_cast<std::uint8_t>(0xb0 | ch), 1, static_cast<std::uint8_t>(t.next(128))}); break;
        case 2: t.event(0, {static_cast<std::uint8_t>(0xb0 | ch), 11, static_cast<std::uint8_t>(40 + t.next(88))}); break;
        case 3: t.event(0, {static_cast<std::uint8_t>(0xb0 | ch), 64, static_cast<std::uint8_t>(t.next(2) * 127)}); break;
        case 4: t.event(0, {static_cast<std::uint8_t>(0xb0 | ch), 10, static_cast<std::uint8_t>(t.next(128))}); break;
        default: t.event(0, {static_cast<std::uint8_t>(0xb0 | ch), 7, static_cast<std::uint8_t>(50 + t.next(78))}); break;
        }
        std::uint32_t wait = 24 + t.next(72);
        while (sounding.size() > static_cast<std::size_t>(density) * 2) {
            const auto [off_ch, off_note] = sounding.front();
            sounding.erase(sounding.begin());
            t.event(wait, {static_cast<std::uint8_t>(0x80 | off_ch), off_note, 0});
            wait = 0;
        }
        t.event(wait, {0xb0, 0, 0});
    }
    for (const auto &[ch, note] : sounding) t.event(0, {static_cast<std::uint8_t>(0x80 | ch), note, 0});
    return t.file();
}

struct Heard {
    std::uint64_t hash = kStart;
    std::uint64_t samples = 0;
    bool opened = false;
};

Heard hear(const std::vector<std::uint8_t> &bytes, const std::string &bank, int passes, std::uint64_t most = ~std::uint64_t{0}) {
    Heard heard;
    std::unique_ptr<nx::FormatContext> fmt;
    if (nx::FormatContext::open_input(fmt, nx::IOContext::from_memory(bytes, "tune.mid")) < 0 || fmt->streams.empty()) return heard;
    const nx::Stream &st = *fmt->streams[0];
    const nx::Codec *codec = nx::find_decoder(st.codecpar.codec_id);
    if (codec == nullptr) return heard;
    auto ctx = nx::CodecContext::alloc_context3(codec);
    nx::parameters_to_context(*ctx, st.codecpar);
    nx::Dictionary options;
    options.set("sound_bank", bank);
    if (ctx->open2(&options) < 0) return heard;
    nx::Packet first;
    if (fmt->read_frame(first) < 0) return heard;
    heard.opened = true;
    const auto data = first.data;
    ctx->send_packet(&first);
    ctx->send_packet(nullptr);
    nx::Frame frame;
    for (int pass = 0; pass < passes && heard.samples < most;) {
        const int ret = ctx->receive_frame(frame);
        if (ret >= 0) {
            const auto count = static_cast<std::size_t>(frame.nb_samples) * 2 * sizeof(float);
            for (std::size_t at = 0; at + sizeof(std::uint64_t) <= count; at += sizeof(std::uint64_t)) {
                std::uint64_t word = 0;
                std::memcpy(&word, frame.data[0].data() + at, sizeof word);
                heard.hash = (heard.hash ^ word) * 0x100000001b3ull;
            }
            heard.samples += static_cast<std::uint64_t>(frame.nb_samples);
            continue;
        }
        if (++pass >= passes) break;
        ctx->flush_buffers();
        nx::Packet again;
        again.data = data;
        again.pts = 0;
        again.dts = 0;
        ctx->send_packet(&again);
        ctx->send_packet(nullptr);
    }
    return heard;
}

std::vector<std::uint8_t> read_file(const char *path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct Expected {
    const char *name;
    std::uint32_t seed;
    int beats;
    int density;
    bool rests;
    std::uint64_t tones;
    std::uint64_t bank;
};

constexpr std::uint64_t kBankPrint = 0xb7f17d31a7d823ffull;
constexpr int kPasses = 3;

const Expected kTunes[] = {
    {"busy", 7, 48, 9, true, 0x9a600fe4bf898a95ull, 0x5a14b386607db2a2ull},
    {"dense", 21, 40, 16, false, 0xe763f0dbf32e93c9ull, 0x47d203f92827cbc8ull},
    {"sparse", 99, 64, 2, true, 0xf67e08ac1bb5cd4full, 0x3dc68ef6cfaf6146ull},
};

void tunes(bool print) {
    const auto bank = read_file(kBank);
    const std::uint64_t print_bank = bank.empty() ? 0 : fnv(kStart, bank.data(), bank.size());
    if (print) std::printf("bank %016llx\n", static_cast<unsigned long long>(print_bank));
    for (const Expected &tune : kTunes) {
        const auto bytes = busy_tune(tune.seed, tune.beats, tune.density, tune.rests);
        const Heard tones = hear(bytes, "", kPasses);
        check(tones.opened && tones.samples > 44100, std::string(tune.name) + ": the tune plays with the built-in tones");
        if (print) std::printf("%s tones %016llx %llu\n", tune.name, static_cast<unsigned long long>(tones.hash), static_cast<unsigned long long>(tones.samples));
        else check(tones.hash == tune.tones, std::string(tune.name) + ": the built-in tones sound sample for sample as before, loops included");
        if (bank.empty()) continue;
        const Heard banked = hear(bytes, kBank, kPasses);
        if (print) std::printf("%s bank %016llx %llu\n", tune.name, static_cast<unsigned long long>(banked.hash), static_cast<unsigned long long>(banked.samples));
        else if (print_bank == kBankPrint) check(banked.hash == tune.bank, std::string(tune.name) + ": the sound bank sounds sample for sample as before, loops included");
    }
    if (!print && !bank.empty() && print_bank != kBankPrint) std::printf("midi_tests: this sound bank is not the one the hashes were made with; its checks are skipped\n");
}

void bench(int count, char **paths) {
    for (int i = 0; i < count; ++i) {
        const auto bytes = read_file(paths[i]);
        timespec before{}, after{};
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &before);
        const Heard heard = hear(bytes, kBank, kPasses, 44100ull * 600);
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &after);
        const double took = static_cast<double>(after.tv_sec - before.tv_sec) + static_cast<double>(after.tv_nsec - before.tv_nsec) * 1e-9;
        const double seconds = static_cast<double>(heard.samples) / 44100.0;
        std::printf("%016llx %8.1f s %7.3f s %7.1fx %s\n", static_cast<unsigned long long>(heard.hash), seconds, took, seconds / took, paths[i]);
    }
}

}

int main(int argc, char **argv) {
    const char *plugins = std::getenv("NXMPEG_PLUGINS");
    nx::load_plugins(plugins != nullptr ? plugins : NXMPEG_PLUGIN_DIR);
    check(nx::find_decoder(nx::CodecID::MIDI) != nullptr, "the midi decoder is registered");
    if (argc > 2 && std::strcmp(argv[1], "--bench") == 0) {
        bench(argc - 2, argv + 2);
        return failures != 0;
    }
    tunes(argc > 1 && std::strcmp(argv[1], "--print") == 0);
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("midi_tests: all checks passed\n");
    return 0;
}
