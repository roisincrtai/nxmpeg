#pragma once

#include "decoders/aac/aac_bitreader.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nx::aac {

enum class ElementType { SCE, CPE, LFE };

struct StreamConfig {
    int object_type = 0;
    int sampling_index = 0;
    int sample_rate = 0;
    int channel_config = 0;
    std::vector<ElementType> elements;
};

struct AdtsHeader {
    int object_type = 0;
    int sampling_index = 0;
    int channel_config = 0;
    int frame_length = 0;
    int header_length = 0;
    int num_blocks = 1;
    bool protection_absent = true;
};

int sampling_rate_for_index(int index);
int sampling_index_for_rate(int rate);
bool elements_for_channel_config(int channel_config, std::vector<ElementType> &elements);
int parse_program_config(BitReader &br, std::vector<ElementType> &elements, int &sampling_index);
int parse_audio_specific_config(const std::uint8_t *data, std::size_t size, StreamConfig &config);
bool is_adts_sync(const std::uint8_t *data, std::size_t size);
int parse_adts_header(const std::uint8_t *data, std::size_t size, AdtsHeader &header);

}
