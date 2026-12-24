#include "decoders/midi/dls.hpp"
#include "libnxcodec/codec_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace nx {

namespace {

constexpr int OUTPUT_RATE = 44100;
constexpr int FRAME_SAMPLES = 1024;
constexpr int MAX_VOICES = 48;
constexpr int MAX_SAMPLE_VOICES = 64;
constexpr int CONTROL_INTERVAL = 32;
constexpr int SPAN = 256;
constexpr int GROUP = 4;
constexpr double SILENCE_DB = 96.0;
constexpr double REVERB_INPUT = 0.0062;
constexpr double DRY_GAIN = 1.08;
constexpr double CHORUS_LEVEL = 0.7;
constexpr double TAIL_SECONDS = 2.0;
constexpr double TWO_PI = 6.283185307179586;

struct MidiEvent {
    double time = 0.0;
    std::uint8_t status = 0;
    std::uint8_t data1 = 0;
    std::uint8_t data2 = 0;
};

struct Patch {
    double ratio;
    double index;
    double index_decay;
    double attack;
    double decay;
    double sustain;
    double release;
};

constexpr std::array<Patch, 16> PATCHES = {{
    {1.0, 1.6, 1.5, 0.002, 1.2, 0.20, 0.30},
    {3.5, 2.5, 3.0, 0.001, 0.8, 0.00, 0.40},
    {1.0, 0.8, 0.0, 0.010, 0.1, 0.90, 0.08},
    {1.0, 1.8, 2.5, 0.002, 1.0, 0.10, 0.25},
    {1.0, 1.2, 2.0, 0.003, 0.5, 0.40, 0.10},
    {1.0, 0.7, 0.0, 0.120, 0.3, 0.85, 0.40},
    {1.0, 0.6, 0.0, 0.150, 0.3, 0.85, 0.50},
    {1.0, 2.2, 0.5, 0.040, 0.2, 0.75, 0.20},
    {2.0, 1.4, 0.2, 0.030, 0.2, 0.80, 0.15},
    {1.0, 0.3, 0.0, 0.060, 0.1, 0.85, 0.15},
    {1.0, 2.5, 0.0, 0.010, 0.2, 0.80, 0.15},
    {0.5, 1.0, 0.0, 0.300, 0.5, 0.80, 0.80},
    {1.41, 2.0, 0.3, 0.100, 0.8, 0.50, 0.80},
    {3.0, 1.8, 2.0, 0.002, 0.7, 0.10, 0.30},
    {1.6, 2.5, 4.0, 0.001, 0.5, 0.00, 0.20},
    {2.7, 3.0, 1.0, 0.050, 1.0, 0.30, 0.60},
}};

enum class Stage { Off, Attack, Decay, Sustain, Release };

struct PanGains {
    double pan = -1.0;
    double left = 0.0;
    double right = 0.0;
    void set(double wanted) {
        if (wanted == pan) return;
        pan = wanted;
        const double angle = wanted * TWO_PI / 4.0;
        left = std::cos(angle);
        right = std::sin(angle);
    }
};

struct Channel {
    int program = 0;
    int bank_msb = 0;
    int bank_lsb = 0;
    double modwheel = 0.0;
    double reverb = 40.0 / 127.0;
    double chorus = 0.0;
    double volume = 100.0 / 127.0;
    double expression = 1.0;
    double pan = 0.5;
    double bend = 0.0;
    double bend_range = 2.0;
    bool sustain = false;
    int rpn_msb = 127;
    int rpn_lsb = 127;
};

struct Voice {
    Stage stage = Stage::Off;
    int channel = 0;
    int note = 0;
    double velocity = 0.0;
    double level = 0.0;
    double time = 0.0;
    double phase_c = 0.0;
    double phase_m = 0.0;
    bool held = false;
    bool drum = false;
    std::uint64_t age = 0;
    double hp_state = 0.0;
    double last_noise = 0.0;
    PanGains pan;
    double freq_note = -1.0;
    double freq_bend = 0.0;
    double freq = 0.0;
};

enum class EnvelopeStage { Delay, Attack, Hold, Decay, Sustain, Release, Off };

struct EnvelopeState {
    EnvelopeStage stage = EnvelopeStage::Delay;
    double time = 0.0;
    double amplitude = 0.0;
    double attenuation = SILENCE_DB;
    double value = 0.0;
    double attack = 0.0;
    double decay = 0.0;
    double sustain_db = SILENCE_DB;
};

struct Remembered {
    std::uint64_t input = ~std::uint64_t{0};
    double value = 0.0;
    template <typename Compute> double get(double x, Compute compute) {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &x, sizeof bits);
        if (bits != input) {
            input = bits;
            value = compute(x);
        }
        return value;
    }
};

struct SampleVoice {
    bool active = false;
    int channel = 0;
    int note = 0;
    int key_group = 0;
    bool drum = false;
    bool held = false;
    bool released = false;
    std::uint64_t age = 0;
    const midi::Region *region = nullptr;
    const midi::Wave *wave = nullptr;
    double position = 0.0;
    double step = 0.0;
    double base_cents = 0.0;
    double gain = 0.0;
    double pan = 0.5;
    double lfo_phase = 0.0;
    double lfo_time = 0.0;
    double control_gain = 0.0;
    PanGains pan_gains;
    EnvelopeState volume;
    EnvelopeState pitch;
    Remembered pitch_factor;
    Remembered volume_factor;
    Remembered tremolo_factor;
};

struct CombFilter {
    CombFilter() = default;
    CombFilter(std::size_t length, double rt60) : buffer(length, 0.0f) {
        feedback = static_cast<float>(std::pow(10.0, -3.0 * static_cast<double>(length) / (rt60 * OUTPUT_RATE)));
    }
    std::size_t room() const { return buffer.size() - index; }
    void advance(std::size_t count) {
        index += count;
        if (index == buffer.size()) index = 0;
    }

    std::vector<float> buffer = std::vector<float>(1, 0.0f);
    std::size_t index = 0;
    float store = 0.0f;
    float feedback = 0.0f;
};

struct AllpassFilter {
    explicit AllpassFilter(std::size_t length = 1) : buffer(length, 0.0f) {}
    std::size_t room() const { return buffer.size() - index; }
    void advance(std::size_t count) {
        index += count;
        if (index == buffer.size()) index = 0;
    }

    std::vector<float> buffer;
    std::size_t index = 0;
};

class Reverb {
public:
    static constexpr double RT60 = 3.8;

    Reverb() {
        static constexpr std::array<std::size_t, COMBS> combs = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
        static constexpr std::array<std::size_t, ALLPASSES> allpasses = {556, 441, 341, 225};
        constexpr std::size_t spread = 23;
        for (std::size_t i = 0; i < combs.size(); ++i) {
            combs_[i] = CombFilter(combs[i], RT60);
            combs_[i + COMBS] = CombFilter(combs[i] + spread, RT60);
        }
        for (std::size_t i = 0; i < allpasses.size(); ++i) {
            allpasses_[i] = AllpassFilter(allpasses[i]);
            allpasses_[i + ALLPASSES] = AllpassFilter(allpasses[i] + spread);
        }
    }

    void process(const float *input, float *left, float *right, int count) {
        auto remaining = static_cast<std::size_t>(count);
        while (remaining > 0) {
            std::size_t part = remaining;
            for (const CombFilter &c : combs_) part = std::min(part, c.room());
            for (const AllpassFilter &a : allpasses_) part = std::min(part, a.room());
            run(input, left, right, part);
            for (CombFilter &c : combs_) c.advance(part);
            for (AllpassFilter &a : allpasses_) a.advance(part);
            input += part;
            left += part;
            right += part;
            remaining -= part;
        }
    }

private:
    static constexpr std::size_t COMBS = 8;
    static constexpr std::size_t ALLPASSES = 4;

    void run(const float *input, float *left, float *right, std::size_t count) {
        constexpr float damping = 0.25f;
        std::array<float *, COMBS * 2> comb{};
        std::array<float, COMBS * 2> store{};
        std::array<float, COMBS * 2> feedback{};
        std::array<float *, ALLPASSES * 2> allpass{};
        for (std::size_t i = 0; i < COMBS * 2; ++i) {
            comb[i] = combs_[i].buffer.data() + combs_[i].index;
            store[i] = combs_[i].store;
            feedback[i] = combs_[i].feedback;
        }
        for (std::size_t i = 0; i < ALLPASSES * 2; ++i) {
            allpass[i] = allpasses_[i].buffer.data() + allpasses_[i].index;
        }
        for (std::size_t n = 0; n < count; ++n) {
            const float in = input[n];
            float l = 0.0f;
            float r = 0.0f;
            for (std::size_t i = 0; i < COMBS; ++i) {
                const float output_left = comb[i][n];
                store[i] = output_left * (1.0f - damping) + store[i] * damping;
                comb[i][n] = in + store[i] * feedback[i];
                l += output_left;
                const float output_right = comb[i + COMBS][n];
                store[i + COMBS] = output_right * (1.0f - damping) + store[i + COMBS] * damping;
                comb[i + COMBS][n] = in + store[i + COMBS] * feedback[i + COMBS];
                r += output_right;
            }
            for (std::size_t i = 0; i < ALLPASSES; ++i) {
                const float delayed_left = allpass[i][n];
                const float output_left = delayed_left - l;
                allpass[i][n] = l + delayed_left * 0.5f;
                l = output_left;
                const float delayed_right = allpass[i + ALLPASSES][n];
                const float output_right = delayed_right - r;
                allpass[i + ALLPASSES][n] = r + delayed_right * 0.5f;
                r = output_right;
            }
            left[n] = l;
            right[n] = r;
        }
        for (std::size_t i = 0; i < COMBS * 2; ++i) {
            combs_[i].store = store[i];
        }
    }

    std::array<CombFilter, COMBS * 2> combs_;
    std::array<AllpassFilter, ALLPASSES * 2> allpasses_;
};

class Chorus {
public:
    Chorus() : left_(kLength, 0.0f), right_(kLength, 0.0f) {}

    void process(float input, float &left, float &right) {
        left_[index_] = input;
        right_[index_] = input;
        phase_ += kRate / OUTPUT_RATE;
        phase_ -= std::floor(phase_);
        std::uint32_t bits = 0;
        std::memcpy(&bits, &input, sizeof bits);
        quiet_ = bits == 0 ? std::min(quiet_ + 1, kLength) : 0;
        if (quiet_ == kLength) {
            left = 0.0f;
            right = 0.0f;
            if (++index_ == kLength) index_ = 0;
            return;
        }
        const double l = kCenter + kDepth * std::sin(TWO_PI * phase_);
        const double r = kCenter + kDepth * std::sin(TWO_PI * (phase_ + 0.25));
        left = read(left_, l);
        right = read(right_, r);
        if (++index_ == kLength) index_ = 0;
    }

private:
    static constexpr std::size_t kLength = 2048;
    static constexpr double kRate = 0.6;
    static constexpr double kCenter = 0.012 * OUTPUT_RATE;
    static constexpr double kDepth = 0.003 * OUTPUT_RATE;

    float read(const std::vector<float> &buffer, double delay) const {
        double position = static_cast<double>(index_) - delay;
        while (position < 0.0) {
            position += static_cast<double>(kLength);
        }
        const auto i = static_cast<std::size_t>(position) % kLength;
        const auto j = (i + 1) % kLength;
        const double fraction = position - std::floor(position);
        return static_cast<float>(buffer[i] + (buffer[j] - buffer[i]) * fraction);
    }

    std::vector<float> left_;
    std::vector<float> right_;
    std::size_t index_ = 0;
    std::size_t quiet_ = kLength;
    double phase_ = 0.0;
};

double tanh_near(double x) {
    const double a = std::min(std::fabs(x), 20.0);
    const double y = 2.0 * a;
    const double k = std::floor(y * 1.4426950408889634 + 0.5);
    const double r = (y - k * 0x1.62e42fee00000p-1) - k * 0x1.a39ef35793c76p-33;
    double p = 1.0 / 6227020800.0;
    p = p * r + 1.0 / 479001600.0;
    p = p * r + 1.0 / 39916800.0;
    p = p * r + 1.0 / 3628800.0;
    p = p * r + 1.0 / 362880.0;
    p = p * r + 1.0 / 40320.0;
    p = p * r + 1.0 / 5040.0;
    p = p * r + 1.0 / 720.0;
    p = p * r + 1.0 / 120.0;
    p = p * r + 1.0 / 24.0;
    p = p * r + 1.0 / 6.0;
    p = p * r + 0.5;
    p = p * r + 1.0;
    p = p * r;
    const auto bits = static_cast<std::uint64_t>(static_cast<std::int64_t>(k) + 1023) << 52;
    double scale = 0.0;
    std::memcpy(&scale, &bits, sizeof scale);
    const double grown = scale * p + (scale - 1.0);
    return grown / (grown + 2.0);
}

void squash(const double *in, float *out, int count) {
    std::array<double, SPAN> near{};
    for (int n = 0; n < count; ++n) {
        near[static_cast<std::size_t>(n)] = tanh_near(in[n]);
    }
    for (int n = 0; n < count; ++n) {
        const double t = near[static_cast<std::size_t>(n)];
        const double margin = t * 0x1p-40;
        const float f = static_cast<float>(t);
        if (static_cast<float>(t - margin) == f && static_cast<float>(t + margin) == f) {
            out[n * 2] = std::copysign(f, static_cast<float>(in[n]));
        } else {
            out[n * 2] = static_cast<float>(std::tanh(in[n]));
        }
    }
}

std::string default_sound_bank() {
#if defined(__APPLE__)
    return "/System/Library/Components/CoreAudio.component/Contents/Resources/gs_instruments.dls";
#else
    return {};
#endif
}

class MidiDecoder final : public CodecImpl {
public:
    bool uses_receive_frame() const override { return true; }

    using CodecImpl::init;

    int init(CodecContext &avctx, const Dictionary &options) override {
        avctx.sample_rate = OUTPUT_RATE;
        avctx.sample_fmt = SampleFormat::FLT;
        avctx.ch_layout = channel_layout_default(2);
        const std::string path = options.get("sound_bank").value_or(default_sound_bank());
        if (!path.empty()) {
            bank_ = midi::SoundBank::load(path);
        }
        return 0;
    }

    int receive_frame(CodecContext &avctx, Frame &frame) override {
        if (!parsed_) {
            Packet pkt;
            const int ret = avctx.get_packet(pkt);
            if (ret < 0) {
                return ret;
            }
            if (parse(pkt.data) < 0) {
                return ERROR_INVALIDDATA;
            }
            parsed_ = true;
        }
        if (finished_) {
            return ERROR_EOF;
        }
        frame.nb_samples = FRAME_SAMPLES;
        frame.format = static_cast<int>(SampleFormat::FLT);
        frame.sample_rate = OUTPUT_RATE;
        frame.ch_layout = channel_layout_default(2);
        const int ret = frame.get_buffer();
        if (ret < 0) {
            return ret;
        }
        frame.pts = sample_;
        frame.time_base = {1, OUTPUT_RATE};
        frame.duration = FRAME_SAMPLES;
        auto *out = reinterpret_cast<float *>(frame.data[0].data());
        render(out, FRAME_SAMPLES);
        return 0;
    }

    void flush(CodecContext &) override {
        next_event_ = 0;
        sample_ = 0;
        finished_ = false;
        channels_ = {};
        for (auto &v : voices_) {
            v = Voice{};
        }
        for (auto &v : sample_voices_) {
            v = SampleVoice{};
        }
        reverb_ = Reverb{};
        chorus_ = Chorus{};
    }

private:
    static bool read_vlq(const std::vector<std::uint8_t> &b, std::size_t &at, std::size_t end, std::uint32_t &value) {
        value = 0;
        for (int i = 0; i < 4; ++i) {
            if (at >= end) {
                return false;
            }
            const std::uint8_t c = b[at++];
            value = (value << 7) | (c & 0x7f);
            if (!(c & 0x80)) {
                return true;
            }
        }
        return false;
    }

    static std::uint32_t be32(const std::vector<std::uint8_t> &b, std::size_t at) {
        return static_cast<std::uint32_t>(b[at]) << 24 | static_cast<std::uint32_t>(b[at + 1]) << 16 |
               static_cast<std::uint32_t>(b[at + 2]) << 8 | b[at + 3];
    }

    int parse(const std::vector<std::uint8_t> &b) {
        if (b.size() < 14 || std::memcmp(b.data(), "MThd", 4) != 0) {
            return ERROR_INVALIDDATA;
        }
        const std::uint32_t header_len = be32(b, 4);
        const int tracks = (b[10] << 8) | b[11];
        const int division = (b[12] << 8) | b[13];
        struct Raw {
            std::uint64_t tick;
            std::uint32_t order;
            std::uint8_t status;
            std::uint8_t d1;
            std::uint8_t d2;
            std::uint32_t tempo;
        };
        std::vector<Raw> raw;
        std::size_t at = 8 + header_len;
        std::uint32_t order = 0;
        for (int t = 0; t < tracks && at + 8 <= b.size(); ++t) {
            if (std::memcmp(b.data() + at, "MTrk", 4) != 0) {
                break;
            }
            const std::uint32_t len = be32(b, at + 4);
            std::size_t p = at + 8;
            const std::size_t end = std::min<std::size_t>(b.size(), p + len);
            std::uint64_t tick = 0;
            std::uint8_t running = 0;
            while (p < end) {
                std::uint32_t delta = 0;
                if (!read_vlq(b, p, end, delta) || p >= end) {
                    break;
                }
                tick += delta;
                std::uint8_t status = b[p];
                if (status & 0x80) {
                    ++p;
                } else {
                    status = running;
                }
                if (status == 0xff) {
                    if (p >= end) {
                        break;
                    }
                    const std::uint8_t type = b[p++];
                    std::uint32_t mlen = 0;
                    if (!read_vlq(b, p, end, mlen)) {
                        break;
                    }
                    if (type == 0x51 && mlen == 3 && p + 3 <= end) {
                        raw.push_back({tick, order++, 0xff, 0x51, 0,
                                       static_cast<std::uint32_t>(b[p] << 16 | b[p + 1] << 8 | b[p + 2])});
                    }
                    p += mlen;
                    if (type == 0x2f) {
                        break;
                    }
                    continue;
                }
                if (status == 0xf0 || status == 0xf7) {
                    std::uint32_t slen = 0;
                    if (!read_vlq(b, p, end, slen)) {
                        break;
                    }
                    p += slen;
                    continue;
                }
                if (!(status & 0x80)) {
                    break;
                }
                running = status;
                const int kind = status & 0xf0;
                const int count = (kind == 0xc0 || kind == 0xd0) ? 1 : 2;
                if (p + static_cast<std::size_t>(count) > end) {
                    break;
                }
                const std::uint8_t d1 = b[p];
                const std::uint8_t d2 = count == 2 ? b[p + 1] : 0;
                p += static_cast<std::size_t>(count);
                raw.push_back({tick, order++, status, d1, d2, 0});
            }
            at = at + 8 + len;
        }
        std::stable_sort(raw.begin(), raw.end(), [](const Raw &a, const Raw &c) {
            return a.tick != c.tick ? a.tick < c.tick : a.order < c.order;
        });
        double seconds_per_tick = 0.5 / std::max(1, division);
        if (division & 0x8000) {
            const int fps = -static_cast<std::int8_t>(division >> 8);
            const int per_frame = division & 0xff;
            seconds_per_tick = 1.0 / std::max(1, fps * per_frame);
        }
        const bool smpte = (division & 0x8000) != 0;
        double time = 0.0;
        std::uint64_t last_tick = 0;
        events_.clear();
        for (const auto &r : raw) {
            time += static_cast<double>(r.tick - last_tick) * seconds_per_tick;
            last_tick = r.tick;
            if (r.status == 0xff) {
                if (!smpte && division > 0) {
                    seconds_per_tick = static_cast<double>(r.tempo) / 1e6 / division;
                }
                continue;
            }
            events_.push_back({time, r.status, r.d1, r.d2});
        }
        end_time_ = events_.empty() ? 0.0 : events_.back().time;
        return 0;
    }

    double next_noise() {
        noise_ ^= noise_ << 13;
        noise_ ^= noise_ >> 7;
        noise_ ^= noise_ << 17;
        return static_cast<double>(noise_ >> 11) / static_cast<double>(1ull << 53) * 2.0 - 1.0;
    }

    void note_on(int ch, int note, int velocity) {
        if (velocity == 0) {
            note_off(ch, note);
            return;
        }
        if (bank_) {
            sample_note_on(ch, note, velocity);
            return;
        }
        Voice *slot = nullptr;
        for (auto &v : voices_) {
            if (v.stage == Stage::Off) {
                slot = &v;
                break;
            }
        }
        if (slot == nullptr) {
            slot = &voices_[0];
            for (auto &v : voices_) {
                const bool better = (v.stage == Stage::Release && slot->stage != Stage::Release) ||
                                    ((v.stage == Stage::Release) == (slot->stage == Stage::Release) && v.age < slot->age);
                if (better) {
                    slot = &v;
                }
            }
        }
        *slot = Voice{};
        slot->stage = Stage::Attack;
        slot->channel = ch;
        slot->note = note;
        slot->velocity = velocity / 127.0;
        slot->drum = ch == 9;
        slot->age = ++age_;
    }

    void note_off(int ch, int note) {
        for (auto &v : sample_voices_) {
            if (v.active && !v.released && v.channel == ch && v.note == note) {
                if (channels_[static_cast<std::size_t>(ch)].sustain) {
                    v.held = true;
                } else {
                    release(v);
                }
            }
        }
        for (auto &v : voices_) {
            if (v.stage != Stage::Off && v.stage != Stage::Release && v.channel == ch && v.note == note) {
                if (channels_[static_cast<std::size_t>(ch)].sustain) {
                    v.held = true;
                } else {
                    v.stage = Stage::Release;
                }
            }
        }
    }

    void control(int ch, int cc, int value) {
        Channel &c = channels_[static_cast<std::size_t>(ch)];
        switch (cc) {
        case 0:
            c.bank_msb = value;
            break;
        case 32:
            c.bank_lsb = value;
            break;
        case 1:
            c.modwheel = value / 127.0;
            break;
        case 91:
            c.reverb = value / 127.0;
            break;
        case 93:
            c.chorus = value / 127.0;
            break;
        case 7:
            c.volume = value / 127.0;
            break;
        case 10:
            c.pan = value / 127.0;
            break;
        case 11:
            c.expression = value / 127.0;
            break;
        case 64:
            c.sustain = value >= 64;
            if (!c.sustain) {
                for (auto &v : sample_voices_) {
                    if (v.active && v.channel == ch && v.held) {
                        v.held = false;
                        release(v);
                    }
                }
                for (auto &v : voices_) {
                    if (v.channel == ch && v.held) {
                        v.held = false;
                        v.stage = Stage::Release;
                    }
                }
            }
            break;
        case 100:
            c.rpn_lsb = value;
            break;
        case 101:
            c.rpn_msb = value;
            break;
        case 6:
            if (c.rpn_msb == 0 && c.rpn_lsb == 0) {
                c.bend_range = value;
            }
            break;
        case 120:
        case 123:
            for (auto &v : sample_voices_) {
                if (v.active && v.channel == ch) {
                    if (cc == 120) {
                        v.active = false;
                    } else {
                        release(v);
                    }
                }
            }
            for (auto &v : voices_) {
                if (v.channel == ch && v.stage != Stage::Off) {
                    v.stage = cc == 120 ? Stage::Off : Stage::Release;
                }
            }
            break;
        case 121: {
            Channel reset;
            reset.program = c.program;
            reset.bank_msb = c.bank_msb;
            reset.bank_lsb = c.bank_lsb;
            reset.volume = c.volume;
            reset.pan = c.pan;
            reset.reverb = c.reverb;
            reset.chorus = c.chorus;
            c = reset;
            break;
        }
        default:
            break;
        }
    }

    void apply(const MidiEvent &e) {
        const int ch = e.status & 0x0f;
        switch (e.status & 0xf0) {
        case 0x80:
            note_off(ch, e.data1);
            break;
        case 0x90:
            note_on(ch, e.data1, e.data2);
            break;
        case 0xb0:
            control(ch, e.data1, e.data2);
            break;
        case 0xc0:
            channels_[static_cast<std::size_t>(ch)].program = e.data1;
            break;
        case 0xe0: {
            const int value = (e.data2 << 7) | e.data1;
            Channel &c = channels_[static_cast<std::size_t>(ch)];
            c.bend = (value - 8192) / 8192.0 * c.bend_range;
            break;
        }
        default:
            break;
        }
    }

    double drum_sample(Voice &v, double dt) {
        const double t = v.time;
        const int n = v.note;
        double out = 0.0;
        double decay = 0.15;
        if (n == 35 || n == 36) {
            const double f = 45.0 + 75.0 * std::exp(-t / 0.04);
            v.phase_c += f * dt;
            out = std::sin(TWO_PI * v.phase_c);
            decay = 0.35;
        } else if (n == 38 || n == 40) {
            v.phase_c += 190.0 * dt;
            out = 0.6 * next_noise() + 0.5 * std::sin(TWO_PI * v.phase_c);
            decay = 0.18;
        } else if (n == 42 || n == 44 || n == 46 || n == 49 || n == 51 || n == 52 || n == 55 || n == 57 || n == 59) {
            const double noise = next_noise();
            out = noise - v.last_noise;
            v.last_noise = noise;
            out *= 0.5;
            decay = (n == 42 || n == 44) ? 0.05 : (n == 46 ? 0.3 : (n == 51 || n == 59 ? 0.8 : 1.2));
        } else if (n == 41 || n == 43 || n == 45 || n == 47 || n == 48 || n == 50) {
            const double base = 80.0 + (n - 41) * 18.0;
            const double f = base * (0.6 + 0.4 * std::exp(-t / 0.08));
            v.phase_c += f * dt;
            out = std::sin(TWO_PI * v.phase_c);
            decay = 0.3;
        } else if (n == 39) {
            out = next_noise();
            decay = 0.12;
        } else {
            out = next_noise() * 0.6;
        }
        const double env = std::exp(-t / decay);
        if (env < 1e-4) {
            v.stage = Stage::Off;
        }
        return out * env;
    }

    double decay_factor(const Patch &p, double dt) {
        Factor &f = factors_[static_cast<std::size_t>(&p - PATCHES.data())];
        if (f.dt != dt) f = {dt, std::exp(-dt / std::max(0.001, p.decay / 4.0)), std::exp(-dt / std::max(0.001, p.release / 4.0))};
        return f.decay;
    }
    double release_factor(const Patch &p, double dt) {
        decay_factor(p, dt);
        return factors_[static_cast<std::size_t>(&p - PATCHES.data())].release;
    }

    double tone_sample(Voice &v, double dt) {
        const Channel &c = channels_[static_cast<std::size_t>(v.channel)];
        const Patch &p = PATCHES[static_cast<std::size_t>((c.program >> 3) & 15)];
        switch (v.stage) {
        case Stage::Attack:
            v.level += dt / std::max(0.001, p.attack);
            if (v.level >= 1.0) {
                v.level = 1.0;
                v.stage = Stage::Decay;
            }
            break;
        case Stage::Decay:
            v.level = p.sustain + (v.level - p.sustain) * decay_factor(p, dt);
            if (p.sustain <= 0.0 && v.level < 1e-4) {
                v.stage = Stage::Off;
            } else if (v.level - p.sustain < 1e-3) {
                v.stage = Stage::Sustain;
            }
            break;
        case Stage::Sustain:
            v.level = p.sustain;
            break;
        case Stage::Release:
            v.level *= release_factor(p, dt);
            if (v.level < 1e-4) {
                v.stage = Stage::Off;
            }
            break;
        case Stage::Off:
            return 0.0;
        }
        if (v.freq_note != v.note || v.freq_bend != c.bend) {
            v.freq_note = v.note;
            v.freq_bend = c.bend;
            v.freq = 440.0 * std::pow(2.0, (v.note - 69 + c.bend) / 12.0);
        }
        const double freq = v.freq;
        v.phase_c += freq * dt;
        v.phase_m += freq * p.ratio * dt;
        v.phase_c -= std::floor(v.phase_c);
        v.phase_m -= std::floor(v.phase_m);
        const double index = p.index * std::exp(-p.index_decay * v.time) * (0.6 + 0.4 * v.velocity);
        return std::sin(TWO_PI * v.phase_c + index * std::sin(TWO_PI * v.phase_m)) * v.level;
    }

    void render(float *out, int count) {
        const double dt = 1.0 / OUTPUT_RATE;
        bool any_voice = false;
        int i = 0;
        while (i < count) {
            const double now = static_cast<double>(sample_) * dt;
            while (next_event_ < events_.size() && events_[next_event_].time <= now) {
                apply(events_[next_event_++]);
            }
            int length = std::min(count - i, SPAN);
            if (next_event_ < events_.size()) {
                const double time = events_[next_event_].time;
                for (int k = 1; k < length; ++k) {
                    if (time <= static_cast<double>(sample_ + k) * dt) {
                        length = k;
                        break;
                    }
                }
            }
            render_span(out + static_cast<std::ptrdiff_t>(i) * 2, length, any_voice);
            i += length;
        }
        const double now = static_cast<double>(sample_) * dt;
        if (next_event_ >= events_.size() && (!any_voice || now > end_time_ + TAIL_SECONDS)) {
            finished_ = true;
        }
    }

    void render_span(float *out, int length, bool &any_voice) {
        const double dt = 1.0 / OUTPUT_RATE;
        std::array<double, SPAN> left{};
        std::array<double, SPAN> right{};
        if (bank_) {
            std::array<double, SPAN> reverb_send{};
            std::array<double, SPAN> chorus_send{};
            const Sends sends{left.data(), right.data(), reverb_send.data(), chorus_send.data()};
            int sounding = 0;
            for (auto &v : sample_voices_) {
                if (!v.active) {
                    continue;
                }
                any_voice = true;
                Sound &sound = sounds_[static_cast<std::size_t>(sounding)];
                if (play(v, sound.samples.data(), length) == 0) {
                    continue;
                }
                v.pan_gains.set(v.pan);
                sound.left = v.pan_gains.left;
                sound.right = v.pan_gains.right;
                const Channel &c = channels_[static_cast<std::size_t>(v.channel)];
                sound.reverb = c.reverb;
                sound.chorus = c.chorus;
                if (++sounding == GROUP) {
                    mix<GROUP>(sounds_.data(), sends, length);
                    sounding = 0;
                }
            }
            switch (sounding) {
            case 3:
                mix<3>(sounds_.data(), sends, length);
                break;
            case 2:
                mix<2>(sounds_.data(), sends, length);
                break;
            case 1:
                mix<1>(sounds_.data(), sends, length);
                break;
            default:
                break;
            }
            std::array<float, SPAN> wet_in{};
            std::array<float, SPAN> wet_left{};
            std::array<float, SPAN> wet_right{};
            for (int n = 0; n < length; ++n) {
                wet_in[static_cast<std::size_t>(n)] = static_cast<float>(reverb_send[n] * REVERB_INPUT);
            }
            reverb_.process(wet_in.data(), wet_left.data(), wet_right.data(), length);
            for (int n = 0; n < length; ++n) {
                float chorus_left = 0.0f;
                float chorus_right = 0.0f;
                chorus_.process(static_cast<float>(chorus_send[n]), chorus_left, chorus_right);
                left[n] += chorus_left * CHORUS_LEVEL;
                right[n] += chorus_right * CHORUS_LEVEL;
                left[n] += wet_left[static_cast<std::size_t>(n)];
                right[n] += wet_right[static_cast<std::size_t>(n)];
            }
        }
        bool tones = false;
        for (const auto &v : voices_) {
            tones = tones || v.stage != Stage::Off;
        }
        if (tones) {
            any_voice = true;
            for (int n = 0; n < length; ++n) {
                for (auto &v : voices_) {
                    if (v.stage == Stage::Off) {
                        continue;
                    }
                    const Channel &c = channels_[static_cast<std::size_t>(v.channel)];
                    const double s = v.drum ? drum_sample(v, dt) : tone_sample(v, dt);
                    v.time += dt;
                    const double gain = 0.16 * v.velocity * v.velocity * c.volume * c.expression;
                    v.pan.set(v.drum ? 0.5 : c.pan);
                    left[n] += s * gain * v.pan.left;
                    right[n] += s * gain * v.pan.right;
                }
            }
        }
        squash(left.data(), out, length);
        squash(right.data(), out + 1, length);
        sample_ += length;
    }

    void sample_note_on(int ch, int note, int velocity) {
        const Channel &c = channels_[static_cast<std::size_t>(ch)];
        const bool drum = ch == 9;
        const midi::Instrument *instrument = bank_->find(drum, c.bank_msb, c.bank_lsb, c.program);
        if (instrument == nullptr) {
            return;
        }
        int started = 0;
        for (const midi::Region &region : instrument->regions) {
            if (note < region.key_low || note > region.key_high || velocity < region.velocity_low || velocity > region.velocity_high) {
                continue;
            }
            if (region.key_group != 0) {
                for (auto &v : sample_voices_) {
                    if (v.active && v.channel == ch && v.key_group == region.key_group) {
                        v.active = false;
                    }
                }
            }
            SampleVoice &v = allocate_sample_voice();
            v = SampleVoice{};
            v.active = true;
            v.channel = ch;
            v.note = note;
            v.drum = drum;
            v.key_group = region.key_group;
            v.age = ++age_;
            v.region = &region;
            v.wave = &bank_->wave(region.wave);
            v.base_cents = (note - region.unity_note) * 100.0 + region.fine_tune;
            const midi::Articulation &art = region.articulation;
            const double velocity_fraction = velocity / 127.0;
            const double exponent = 2.0 * art.velocity_attenuation_db / SILENCE_DB;
            v.gain = region.gain * std::pow(velocity_fraction, exponent);
            v.pan = std::clamp(0.5 + art.pan + (c.pan - 0.5), 0.0, 1.0);
            start_envelope(v.volume, art.volume, note, velocity);
            start_envelope(v.pitch, art.pitch, note, velocity);
            v.volume.attenuation = SILENCE_DB;
            update_control(v, 0.0);
            if (++started >= 2) {
                break;
            }
        }
    }

    SampleVoice &allocate_sample_voice() {
        SampleVoice *best = &sample_voices_[0];
        for (auto &v : sample_voices_) {
            if (!v.active) {
                return v;
            }
            const bool better = (v.released && !best->released) || (v.released == best->released && v.age < best->age);
            if (better) {
                best = &v;
            }
        }
        return *best;
    }

    static void start_envelope(EnvelopeState &e, const midi::Envelope &shape, int note, int velocity) {
        e = EnvelopeState{};
        e.attack = shape.attack * std::pow(2.0, -shape.velocity_to_attack * (velocity / 128.0) / 1200.0);
        e.decay = shape.decay * std::pow(2.0, shape.key_to_decay * (note / 128.0) / 1200.0);
        e.stage = shape.delay > 0.0 ? EnvelopeStage::Delay : EnvelopeStage::Attack;
        e.sustain_db = shape.sustain <= 1e-5 ? SILENCE_DB : -20.0 * std::log10(shape.sustain);
    }

    void release(SampleVoice &v) {
        v.released = true;
        for (EnvelopeState *e : {&v.volume, &v.pitch}) {
            if (e->stage == EnvelopeStage::Off) {
                continue;
            }
            if (e->stage == EnvelopeStage::Delay || e->stage == EnvelopeStage::Attack) {
                e->attenuation = e->amplitude > 1e-5 ? -20.0 * std::log10(e->amplitude) : SILENCE_DB;
            }
            e->stage = EnvelopeStage::Release;
        }
    }

    static void advance_volume(EnvelopeState &e, const midi::Envelope &shape, double dt) {
        e.time += dt;
        const double sustain_db = e.sustain_db;
        switch (e.stage) {
        case EnvelopeStage::Delay:
            e.amplitude = 0.0;
            if (e.time >= shape.delay) {
                e.stage = EnvelopeStage::Attack;
                e.time = 0.0;
            }
            break;
        case EnvelopeStage::Attack:
            e.amplitude = e.attack <= 0.0 ? 1.0 : 1.0 - std::pow(1.0 - std::min(1.0, e.time / e.attack), 4.0);
            if (e.time >= e.attack) {
                e.amplitude = 1.0;
                e.stage = EnvelopeStage::Hold;
                e.time = 0.0;
                e.attenuation = 0.0;
            }
            break;
        case EnvelopeStage::Hold:
            e.attenuation = 0.0;
            if (e.time >= shape.hold) {
                e.stage = EnvelopeStage::Decay;
                e.time = 0.0;
            }
            break;
        case EnvelopeStage::Decay:
            e.attenuation = e.decay <= 0.0 ? sustain_db : e.attenuation + SILENCE_DB / e.decay * dt;
            if (e.attenuation >= sustain_db) {
                e.attenuation = sustain_db;
                e.stage = sustain_db >= SILENCE_DB ? EnvelopeStage::Off : EnvelopeStage::Sustain;
            }
            break;
        case EnvelopeStage::Sustain:
            e.attenuation = sustain_db;
            break;
        case EnvelopeStage::Release:
            e.attenuation += shape.release <= 0.0 ? SILENCE_DB : SILENCE_DB / shape.release * dt;
            if (e.attenuation >= SILENCE_DB) {
                e.stage = EnvelopeStage::Off;
            }
            break;
        case EnvelopeStage::Off:
            break;
        }
    }

    static double volume_gain(const EnvelopeState &e, Remembered &factor) {
        switch (e.stage) {
        case EnvelopeStage::Delay:
        case EnvelopeStage::Attack:
            return e.amplitude;
        case EnvelopeStage::Off:
            return 0.0;
        default:
            return factor.get(e.attenuation, [](double attenuation) { return std::pow(10.0, -attenuation / 20.0); });
        }
    }

    static void advance_pitch(EnvelopeState &e, const midi::Envelope &shape, double dt) {
        e.time += dt;
        switch (e.stage) {
        case EnvelopeStage::Delay:
            if (e.time >= shape.delay) {
                e.stage = EnvelopeStage::Attack;
                e.time = 0.0;
            }
            break;
        case EnvelopeStage::Attack:
            e.value = e.attack <= 0.0 ? 1.0 : std::min(1.0, e.time / e.attack);
            if (e.value >= 1.0) {
                e.stage = EnvelopeStage::Hold;
                e.time = 0.0;
            }
            break;
        case EnvelopeStage::Hold:
            if (e.time >= shape.hold) {
                e.stage = EnvelopeStage::Decay;
                e.time = 0.0;
            }
            break;
        case EnvelopeStage::Decay:
            e.value = e.decay <= 0.0 ? shape.sustain : std::max(shape.sustain, e.value - dt / e.decay);
            if (e.value <= shape.sustain) {
                e.stage = EnvelopeStage::Sustain;
            }
            break;
        case EnvelopeStage::Sustain:
            e.value = shape.sustain;
            break;
        case EnvelopeStage::Release:
            e.value = shape.release <= 0.0 ? 0.0 : std::max(0.0, e.value - dt / shape.release);
            if (e.value <= 0.0) {
                e.stage = EnvelopeStage::Off;
            }
            break;
        case EnvelopeStage::Off:
            e.value = 0.0;
            break;
        }
    }

    void update_control(SampleVoice &v, double dt) {
        if (v.region == nullptr) {
            v.active = false;
            return;
        }
        const midi::Articulation &art = v.region->articulation;
        const Channel &c = channels_[static_cast<std::size_t>(v.channel)];
        advance_volume(v.volume, art.volume, dt);
        advance_pitch(v.pitch, art.pitch, dt);
        if (v.volume.stage == EnvelopeStage::Off) {
            v.active = false;
            return;
        }
        v.lfo_time += dt;
        const double pitch_depth = art.lfo_pitch_cents + c.modwheel * art.modwheel_pitch_cents;
        const double volume_depth = art.lfo_volume_db + c.modwheel * art.modwheel_volume_db;
        double lfo = 0.0;
        if (v.lfo_time >= art.lfo_delay) {
            v.lfo_phase += art.lfo_frequency * dt;
            v.lfo_phase -= std::floor(v.lfo_phase);
            if (pitch_depth != 0.0 || volume_depth != 0.0) {
                lfo = std::sin(TWO_PI * v.lfo_phase);
            }
        }
        const double cents = v.base_cents + c.bend * 100.0 + v.pitch.value * art.pitch_envelope_cents + lfo * pitch_depth;
        v.step = static_cast<double>(v.wave->sample_rate) / OUTPUT_RATE *
                 v.pitch_factor.get(cents, [](double x) { return std::pow(2.0, x / 1200.0); });
        const double tremolo_db = (lfo * 0.5 + 0.5) * volume_depth;
        const double channel_gain = c.volume * c.volume * c.expression * c.expression;
        v.control_gain = DRY_GAIN * v.gain * channel_gain * volume_gain(v.volume, v.volume_factor) *
                         v.tremolo_factor.get(tremolo_db, [](double x) { return std::pow(10.0, -x / 20.0); });
    }

    struct Sound {
        std::array<double, SPAN> samples;
        double left;
        double right;
        double reverb;
        double chorus;
    };

    struct Sends {
        double *left;
        double *right;
        double *reverb;
        double *chorus;
    };

    template <int Count> static void mix(const Sound *sounds, const Sends &sends, int length) {
        for (int n = 0; n < length; ++n) {
            double left = sends.left[n];
            double right = sends.right[n];
            double reverb = sends.reverb[n];
            double chorus = sends.chorus[n];
            for (int j = 0; j < Count; ++j) {
                const Sound &sound = sounds[j];
                const double g = sound.samples[static_cast<std::size_t>(n)];
                left += g * sound.left;
                right += g * sound.right;
                reverb += g * sound.reverb;
                chorus += g * sound.chorus;
            }
            sends.left[n] = left;
            sends.right[n] = right;
            sends.reverb[n] = reverb;
            sends.chorus[n] = chorus;
        }
    }

    int play(SampleVoice &v, double *out, int length) {
        const double dt = 1.0 / OUTPUT_RATE;
        std::int64_t at = sample_;
        int n = 0;
        while (n < length) {
            const auto phase = static_cast<int>(at % CONTROL_INTERVAL);
            if (phase == 0) {
                update_control(v, CONTROL_INTERVAL * dt);
            }
            const int part = std::min(length - n, CONTROL_INTERVAL - phase);
            const int heard = fetch(v, out + n, part);
            const double gain = v.control_gain;
            for (int j = n; j < n + heard; ++j) {
                out[j] = out[j] * gain;
            }
            n += heard;
            at += heard;
            if (heard < part) {
                break;
            }
        }
        std::fill(out + n, out + length, 0.0);
        return n;
    }

    static int fetch(SampleVoice &v, double *out, int length) {
        if (!v.active) {
            return 0;
        }
        const midi::Region &r = *v.region;
        const float *data = v.wave->samples.data();
        const std::size_t size = v.wave->samples.size();
        const double loop_end = static_cast<double>(r.loop_start) + static_cast<double>(r.loop_length);
        const double loop_length = static_cast<double>(r.loop_length);
        const std::size_t loop_start = r.loop_start;
        const bool looped = r.looped;
        const double step = v.step;
        double position = v.position;
        const double reach = std::min(looped ? loop_end : static_cast<double>(size), static_cast<double>(size)) - 1.0 - step;
        int n = 0;
        for (; n < length && position < reach; ++n) {
            const auto index = static_cast<std::size_t>(position);
            const double fraction = position - static_cast<double>(index);
            const double s0 = data[index];
            const double s1 = data[index + 1];
            position += step;
            out[n] = s0 + (s1 - s0) * fraction;
        }
        for (; n < length; ++n) {
            const auto index = static_cast<std::size_t>(position);
            if (index >= size) {
                v.active = false;
                break;
            }
            const double fraction = position - static_cast<double>(index);
            std::size_t next = index + 1;
            if (looped && static_cast<double>(next) >= loop_end) {
                next = loop_start;
            }
            const double s0 = data[index];
            const double s1 = next < size ? data[next] : 0.0;
            position += step;
            if (looped) {
                while (position >= loop_end) {
                    position -= loop_length;
                }
            } else if (position >= static_cast<double>(size)) {
                v.active = false;
                break;
            }
            out[n] = s0 + (s1 - s0) * fraction;
        }
        v.position = position;
        return n;
    }

    std::shared_ptr<const midi::SoundBank> bank_;
    std::array<SampleVoice, MAX_SAMPLE_VOICES> sample_voices_{};
    std::array<Sound, GROUP> sounds_{};
    Reverb reverb_;
    Chorus chorus_;
    bool parsed_ = false;
    bool finished_ = false;
    std::vector<MidiEvent> events_;
    std::size_t next_event_ = 0;
    double end_time_ = 0.0;
    std::int64_t sample_ = 0;
    std::array<Channel, 16> channels_{};
    std::array<Voice, MAX_VOICES> voices_{};
    std::uint64_t age_ = 0;
    std::uint64_t noise_ = 0x9e3779b97f4a7c15ull;
    struct Factor {
        double dt = 0.0;
        double decay = 0.0;
        double release = 0.0;
    };
    std::array<Factor, 16> factors_{};
};

const CodecRegistrar registrar{Codec{"midi", "MIDI sequence synthesizer (DLS wavetable, FM fallback)", MediaType::AUDIO, CodecID::MIDI,
                                     CODEC_CAP_DELAY, [] { return std::make_unique<MidiDecoder>(); }}};

}

}
