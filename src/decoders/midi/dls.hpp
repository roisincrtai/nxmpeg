#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace nx::midi {

struct Envelope {
    double delay = 0.0;
    double attack = 0.0;
    double hold = 0.0;
    double decay = 0.0;
    double sustain = 1.0;
    double release = 0.0;
    double velocity_to_attack = 0.0;
    double key_to_decay = 0.0;
};

struct Articulation {
    Envelope volume;
    Envelope pitch;
    double pitch_envelope_cents = 0.0;
    double lfo_frequency = 5.0;
    double lfo_delay = 0.0;
    double lfo_pitch_cents = 0.0;
    double lfo_volume_db = 0.0;
    double modwheel_pitch_cents = 0.0;
    double modwheel_volume_db = 0.0;
    double pan = 0.0;
    double velocity_attenuation_db = 96.0;
};

struct Wave {
    std::vector<float> samples;
    int sample_rate = 22050;
    int unity_note = 60;
    double fine_tune = 0.0;
    double gain = 1.0;
    bool looped = false;
    std::uint32_t loop_start = 0;
    std::uint32_t loop_length = 0;
};

struct Region {
    int key_low = 0;
    int key_high = 127;
    int velocity_low = 0;
    int velocity_high = 127;
    int key_group = 0;
    std::size_t wave = 0;
    bool has_sample = false;
    int unity_note = 60;
    double fine_tune = 0.0;
    double gain = 1.0;
    bool looped = false;
    std::uint32_t loop_start = 0;
    std::uint32_t loop_length = 0;
    Articulation articulation;
};

struct Instrument {
    bool drum = false;
    int bank_msb = 0;
    int bank_lsb = 0;
    int program = 0;
    std::vector<Region> regions;
};

class SoundBank {
public:
    static std::shared_ptr<const SoundBank> load(const std::string &path);

    const Instrument *find(bool drum, int bank_msb, int bank_lsb, int program) const;
    const Wave &wave(std::size_t index) const { return waves_[index]; }
    std::size_t wave_count() const { return waves_.size(); }

private:
    bool parse(const std::vector<std::uint8_t> &bytes);

    std::vector<Instrument> instruments_;
    std::vector<Wave> waves_;
};

}
