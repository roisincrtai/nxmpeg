#include "decoders/midi/dls.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>

namespace nx::midi {

namespace {

constexpr std::uint16_t SRC_NONE = 0x0000;
constexpr std::uint16_t SRC_LFO = 0x0001;
constexpr std::uint16_t SRC_KEYONVELOCITY = 0x0002;
constexpr std::uint16_t SRC_KEYNUMBER = 0x0003;
constexpr std::uint16_t SRC_EG2 = 0x0005;
constexpr std::uint16_t SRC_CC1 = 0x0081;

constexpr std::uint16_t DST_ATTENUATION = 0x0001;
constexpr std::uint16_t DST_PITCH = 0x0003;
constexpr std::uint16_t DST_PAN = 0x0004;
constexpr std::uint16_t DST_LFO_FREQUENCY = 0x0104;
constexpr std::uint16_t DST_LFO_STARTDELAY = 0x0105;
constexpr std::uint16_t DST_EG1_ATTACKTIME = 0x0206;
constexpr std::uint16_t DST_EG1_DECAYTIME = 0x0207;
constexpr std::uint16_t DST_EG1_RELEASETIME = 0x0209;
constexpr std::uint16_t DST_EG1_SUSTAINLEVEL = 0x020a;
constexpr std::uint16_t DST_EG1_DELAYTIME = 0x020b;
constexpr std::uint16_t DST_EG1_HOLDTIME = 0x020c;
constexpr std::uint16_t DST_EG2_ATTACKTIME = 0x030a;
constexpr std::uint16_t DST_EG2_DECAYTIME = 0x030b;
constexpr std::uint16_t DST_EG2_RELEASETIME = 0x030d;
constexpr std::uint16_t DST_EG2_SUSTAINLEVEL = 0x030e;
constexpr std::uint16_t DST_EG2_DELAYTIME = 0x030f;
constexpr std::uint16_t DST_EG2_HOLDTIME = 0x0310;

constexpr std::uint32_t DRUM_BANK_FLAG = 0x80000000u;

struct Chunk {
    char id[4];
    std::size_t data = 0;
    std::size_t size = 0;
    bool is(const char *name) const { return std::memcmp(id, name, 4) == 0; }
};

class Reader {
public:
    explicit Reader(const std::vector<std::uint8_t> &bytes) : b_(bytes) {}

    std::uint16_t u16(std::size_t at) const { return at + 2 <= b_.size() ? static_cast<std::uint16_t>(b_[at] | b_[at + 1] << 8) : 0; }
    std::uint32_t u32(std::size_t at) const {
        return at + 4 <= b_.size() ? static_cast<std::uint32_t>(b_[at] | b_[at + 1] << 8 | b_[at + 2] << 16) |
                                         static_cast<std::uint32_t>(b_[at + 3]) << 24
                                   : 0;
    }
    std::int32_t s32(std::size_t at) const { return static_cast<std::int32_t>(u32(at)); }
    bool fourcc(std::size_t at, const char *name) const { return at + 4 <= b_.size() && std::memcmp(b_.data() + at, name, 4) == 0; }

    std::vector<Chunk> chunks(std::size_t begin, std::size_t end) const {
        std::vector<Chunk> list;
        end = std::min(end, b_.size());
        std::size_t at = begin;
        while (at + 8 <= end) {
            Chunk c;
            std::memcpy(c.id, b_.data() + at, 4);
            c.size = u32(at + 4);
            c.data = at + 8;
            if (c.data + c.size > end) {
                break;
            }
            list.push_back(c);
            at = c.data + c.size + (c.size & 1);
        }
        return list;
    }

    const std::vector<std::uint8_t> &bytes() const { return b_; }

private:
    const std::vector<std::uint8_t> &b_;
};

double timecents(std::int32_t scale) {
    if (scale == INT32_MIN) {
        return 0.0;
    }
    return std::pow(2.0, static_cast<double>(scale) / 65536.0 / 1200.0);
}

double permille(std::int32_t scale) {
    const double value = std::abs(scale) > 1000 ? static_cast<double>(scale) / 65536.0 : static_cast<double>(scale);
    return value / 1000.0;
}

void apply_connection(Articulation &art, std::uint16_t source, std::uint16_t control, std::uint16_t destination, std::int32_t scale) {
    const double value = static_cast<double>(scale) / 65536.0;
    if (source == SRC_NONE && control == SRC_NONE) {
        switch (destination) {
        case DST_PAN:
            art.pan = permille(scale);
            break;
        case DST_LFO_FREQUENCY:
            art.lfo_frequency = 440.0 * std::pow(2.0, (value - 6900.0) / 1200.0);
            break;
        case DST_LFO_STARTDELAY:
            art.lfo_delay = timecents(scale);
            break;
        case DST_EG1_ATTACKTIME:
            art.volume.attack = timecents(scale);
            break;
        case DST_EG1_DECAYTIME:
            art.volume.decay = timecents(scale);
            break;
        case DST_EG1_RELEASETIME:
            art.volume.release = timecents(scale);
            break;
        case DST_EG1_SUSTAINLEVEL:
            art.volume.sustain = std::clamp(permille(scale), 0.0, 1.0);
            break;
        case DST_EG1_DELAYTIME:
            art.volume.delay = timecents(scale);
            break;
        case DST_EG1_HOLDTIME:
            art.volume.hold = timecents(scale);
            break;
        case DST_EG2_ATTACKTIME:
            art.pitch.attack = timecents(scale);
            break;
        case DST_EG2_DECAYTIME:
            art.pitch.decay = timecents(scale);
            break;
        case DST_EG2_RELEASETIME:
            art.pitch.release = timecents(scale);
            break;
        case DST_EG2_SUSTAINLEVEL:
            art.pitch.sustain = std::clamp(permille(scale), 0.0, 1.0);
            break;
        case DST_EG2_DELAYTIME:
            art.pitch.delay = timecents(scale);
            break;
        case DST_EG2_HOLDTIME:
            art.pitch.hold = timecents(scale);
            break;
        default:
            break;
        }
        return;
    }
    if (source == SRC_LFO && control == SRC_NONE) {
        if (destination == DST_ATTENUATION) {
            art.lfo_volume_db = std::abs(value) / 10.0;
        } else if (destination == DST_PITCH) {
            art.lfo_pitch_cents = value;
        }
    } else if (source == SRC_LFO && control == SRC_CC1) {
        if (destination == DST_ATTENUATION) {
            art.modwheel_volume_db = std::abs(value) / 10.0;
        } else if (destination == DST_PITCH) {
            art.modwheel_pitch_cents = value;
        }
    } else if (source == SRC_KEYONVELOCITY) {
        if (destination == DST_ATTENUATION) {
            art.velocity_attenuation_db = std::abs(value) / 10.0;
        } else if (destination == DST_EG1_ATTACKTIME) {
            art.volume.velocity_to_attack = value;
        } else if (destination == DST_EG2_ATTACKTIME) {
            art.pitch.velocity_to_attack = value;
        }
    } else if (source == SRC_KEYNUMBER) {
        if (destination == DST_EG1_DECAYTIME) {
            art.volume.key_to_decay = value;
        } else if (destination == DST_EG2_DECAYTIME) {
            art.pitch.key_to_decay = value;
        }
    } else if (source == SRC_EG2 && destination == DST_PITCH) {
        art.pitch_envelope_cents = value;
    }
}

bool read_articulation(const Reader &r, const Chunk &list, Articulation &art) {
    bool found = false;
    for (const Chunk &c : r.chunks(list.data + 4, list.data + list.size)) {
        if (!c.is("art1") && !c.is("art2")) {
            continue;
        }
        const std::uint32_t header = r.u32(c.data);
        const std::uint32_t count = r.u32(c.data + 4);
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::size_t at = c.data + header + i * 12;
            if (at + 12 > c.data + c.size) {
                break;
            }
            apply_connection(art, r.u16(at), r.u16(at + 2), r.u16(at + 4), r.s32(at + 8));
        }
        found = true;
    }
    return found;
}

struct SampleInfo {
    int unity_note = 60;
    double fine_tune = 0.0;
    double gain = 1.0;
    bool looped = false;
    std::uint32_t loop_start = 0;
    std::uint32_t loop_length = 0;
};

SampleInfo read_wsmp(const Reader &r, const Chunk &c) {
    SampleInfo info;
    const std::uint32_t header = r.u32(c.data);
    info.unity_note = r.u16(c.data + 4);
    info.fine_tune = static_cast<std::int16_t>(r.u16(c.data + 6));
    info.gain = std::pow(10.0, static_cast<double>(r.s32(c.data + 8)) / 655360.0 / 20.0);
    const std::uint32_t loops = r.u32(c.data + 16);
    if (loops > 0 && header + 16 <= c.size) {
        const std::size_t at = c.data + header;
        info.looped = true;
        info.loop_start = r.u32(at + 8);
        info.loop_length = r.u32(at + 12);
    }
    return info;
}

bool is_list(const Reader &r, const Chunk &c, const char *type) {
    return c.is("LIST") && r.fourcc(c.data, type);
}

}

std::shared_ptr<const SoundBank> SoundBank::load(const std::string &path) {
    static std::mutex mutex;
    static std::map<std::string, std::shared_ptr<const SoundBank>> cache;
    std::lock_guard lock(mutex);
    if (auto found = cache.find(path); found != cache.end()) {
        return found->second;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return nullptr;
    }
    const std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    auto bank = std::make_shared<SoundBank>();
    if (!bank->parse(bytes)) {
        return nullptr;
    }
    cache[path] = bank;
    return bank;
}

bool SoundBank::parse(const std::vector<std::uint8_t> &bytes) {
    const Reader r(bytes);
    if (!r.fourcc(0, "RIFF") || !r.fourcc(8, "DLS ")) {
        return false;
    }
    std::vector<std::uint32_t> cues;
    std::map<std::size_t, std::size_t> wave_by_offset;
    struct PendingRegion {
        std::size_t instrument;
        std::size_t region;
        std::uint32_t table_index;
    };
    std::vector<PendingRegion> links;

    for (const Chunk &top : r.chunks(12, bytes.size())) {
        if (top.is("ptbl")) {
            const std::uint32_t header = r.u32(top.data);
            const std::uint32_t count = r.u32(top.data + 4);
            for (std::uint32_t i = 0; i < count && header + (i + 1) * 4 <= top.size; ++i) {
                cues.push_back(r.u32(top.data + header + i * 4));
            }
        } else if (is_list(r, top, "lins")) {
            for (const Chunk &ins : r.chunks(top.data + 4, top.data + top.size)) {
                if (!is_list(r, ins, "ins ")) {
                    continue;
                }
                Instrument instrument;
                Articulation instrument_art;
                std::vector<Chunk> region_lists;
                for (const Chunk &c : r.chunks(ins.data + 4, ins.data + ins.size)) {
                    if (c.is("insh")) {
                        const std::uint32_t bank = r.u32(c.data + 4);
                        instrument.drum = (bank & DRUM_BANK_FLAG) != 0;
                        instrument.bank_msb = static_cast<int>((bank >> 8) & 0x7f);
                        instrument.bank_lsb = static_cast<int>(bank & 0x7f);
                        instrument.program = static_cast<int>(r.u32(c.data + 8) & 0x7f);
                    } else if (is_list(r, c, "lart") || is_list(r, c, "lar2")) {
                        read_articulation(r, c, instrument_art);
                    } else if (is_list(r, c, "lrgn")) {
                        for (const Chunk &rgn : r.chunks(c.data + 4, c.data + c.size)) {
                            if (is_list(r, rgn, "rgn ") || is_list(r, rgn, "rgn2")) {
                                region_lists.push_back(rgn);
                            }
                        }
                    }
                }
                const std::size_t instrument_index = instruments_.size();
                for (const Chunk &rgn : region_lists) {
                    Region region;
                    Articulation region_art = instrument_art;
                    bool has_link = false;
                    std::uint32_t table_index = 0;
                    for (const Chunk &c : r.chunks(rgn.data + 4, rgn.data + rgn.size)) {
                        if (c.is("rgnh")) {
                            region.key_low = r.u16(c.data);
                            region.key_high = r.u16(c.data + 2);
                            region.velocity_low = r.u16(c.data + 4);
                            region.velocity_high = r.u16(c.data + 6);
                            region.key_group = r.u16(c.data + 10);
                        } else if (c.is("wsmp")) {
                            const SampleInfo info = read_wsmp(r, c);
                            region.has_sample = true;
                            region.unity_note = info.unity_note;
                            region.fine_tune = info.fine_tune;
                            region.gain = info.gain;
                            region.looped = info.looped;
                            region.loop_start = info.loop_start;
                            region.loop_length = info.loop_length;
                        } else if (c.is("wlnk")) {
                            table_index = r.u32(c.data + 8);
                            has_link = true;
                        } else if (is_list(r, c, "lart") || is_list(r, c, "lar2")) {
                            Articulation own;
                            if (read_articulation(r, c, own)) {
                                region_art = own;
                            }
                        }
                    }
                    if (!has_link) {
                        continue;
                    }
                    if (region.velocity_high == 0) {
                        region.velocity_high = 127;
                    }
                    region.articulation = region_art;
                    links.push_back({instrument_index, instrument.regions.size(), table_index});
                    instrument.regions.push_back(region);
                }
                instruments_.push_back(std::move(instrument));
            }
        } else if (is_list(r, top, "wvpl")) {
            const std::size_t pool = top.data + 4;
            for (const Chunk &w : r.chunks(pool, top.data + top.size)) {
                if (!is_list(r, w, "wave")) {
                    continue;
                }
                Wave wave;
                int channels = 1;
                int bits = 8;
                Chunk data{};
                bool has_data = false;
                for (const Chunk &c : r.chunks(w.data + 4, w.data + w.size)) {
                    if (c.is("fmt ")) {
                        channels = std::max<int>(1, r.u16(c.data + 2));
                        wave.sample_rate = static_cast<int>(r.u32(c.data + 4));
                        bits = r.u16(c.data + 14);
                    } else if (c.is("data")) {
                        data = c;
                        has_data = true;
                    } else if (c.is("wsmp")) {
                        const SampleInfo info = read_wsmp(r, c);
                        wave.unity_note = info.unity_note;
                        wave.fine_tune = info.fine_tune;
                        wave.gain = info.gain;
                        wave.looped = info.looped;
                        wave.loop_start = info.loop_start;
                        wave.loop_length = info.loop_length;
                    }
                }
                if (!has_data || (bits != 8 && bits != 16) || wave.sample_rate <= 0) {
                    continue;
                }
                const std::size_t bytes_per_frame = static_cast<std::size_t>(bits / 8 * channels);
                const std::size_t frames = data.size / bytes_per_frame;
                wave.samples.resize(frames);
                for (std::size_t i = 0; i < frames; ++i) {
                    const std::size_t at = data.data + i * bytes_per_frame;
                    wave.samples[i] = bits == 8 ? (static_cast<float>(bytes[at]) - 128.0f) / 128.0f
                                                : static_cast<float>(static_cast<std::int16_t>(r.u16(at))) / 32768.0f;
                }
                wave_by_offset[w.data - 8 - pool] = waves_.size();
                waves_.push_back(std::move(wave));
            }
        }
    }

    for (const auto &link : links) {
        Region &region = instruments_[link.instrument].regions[link.region];
        bool resolved = false;
        if (link.table_index < cues.size()) {
            if (auto found = wave_by_offset.find(cues[link.table_index]); found != wave_by_offset.end()) {
                region.wave = found->second;
                resolved = true;
            }
        }
        if (!resolved) {
            region.key_low = 1;
            region.key_high = 0;
            continue;
        }
        if (!region.has_sample) {
            const Wave &w = waves_[region.wave];
            region.unity_note = w.unity_note;
            region.fine_tune = w.fine_tune;
            region.gain = w.gain;
            region.looped = w.looped;
            region.loop_start = w.loop_start;
            region.loop_length = w.loop_length;
        }
        const std::size_t frames = waves_[region.wave].samples.size();
        if (region.looped && (region.loop_length == 0 || region.loop_start + region.loop_length > frames)) {
            region.looped = false;
        }
    }
    return !instruments_.empty() && !waves_.empty();
}

const Instrument *SoundBank::find(bool drum, int bank_msb, int bank_lsb, int program) const {
    const Instrument *fallback = nullptr;
    const Instrument *same_program = nullptr;
    for (const Instrument &i : instruments_) {
        if (i.drum != drum) {
            continue;
        }
        if (i.program == program) {
            if (i.bank_msb == bank_msb && i.bank_lsb == bank_lsb) {
                return &i;
            }
            if (i.bank_msb == 0 && i.bank_lsb == 0) {
                same_program = &i;
            } else if (same_program == nullptr && drum) {
                same_program = &i;
            }
        }
        if (fallback == nullptr && i.program == 0 && i.bank_msb == 0) {
            fallback = &i;
        }
    }
    if (same_program != nullptr) {
        return same_program;
    }
    if (drum) {
        if (fallback != nullptr) {
            return fallback;
        }
        for (const Instrument &i : instruments_) {
            if (i.drum) {
                return &i;
            }
        }
    }
    return nullptr;
}

}
