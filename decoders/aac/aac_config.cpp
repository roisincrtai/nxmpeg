#include "decoders/aac/aac_config.hpp"

#include "libnxutil/error.hpp"

#include <array>
#include <utility>

namespace nx::aac {

namespace {

constexpr std::array<int, 13> sampling_rates{96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                             22050, 16000, 12000, 11025, 8000,  7350};

constexpr std::array<int, 12> sampling_rate_thresholds{92017, 75132, 55426, 46009, 37566, 27713,
                                                       23004, 18783, 13856, 11502, 9391,  0};

constexpr int object_type_lc = 2;
constexpr int object_type_sbr = 5;
constexpr int object_type_ps = 29;

int read_object_type(BitReader &br) {
    int type = static_cast<int>(br.read(5));
    if (type == 31) {
        type = 32 + static_cast<int>(br.read(6));
    }
    return type;
}

int read_sampling(BitReader &br, int &index, int &rate) {
    index = static_cast<int>(br.read(4));
    if (index == 15) {
        rate = static_cast<int>(br.read(24));
        if (rate <= 0) {
            return ERROR_INVALIDDATA;
        }
        index = sampling_index_for_rate(rate);
        return 0;
    }
    if (index >= static_cast<int>(sampling_rates.size())) {
        return ERROR_INVALIDDATA;
    }
    rate = sampling_rates[static_cast<std::size_t>(index)];
    return 0;
}

int count_channels(const std::vector<ElementType> &elements) {
    int n = 0;
    for (ElementType e : elements) {
        n += e == ElementType::CPE ? 2 : 1;
    }
    return n;
}

}

int sampling_rate_for_index(int index) {
    if (index < 0 || index >= static_cast<int>(sampling_rates.size())) {
        return 0;
    }
    return sampling_rates[static_cast<std::size_t>(index)];
}

int sampling_index_for_rate(int rate) {
    for (std::size_t i = 0; i < sampling_rate_thresholds.size(); ++i) {
        if (rate >= sampling_rate_thresholds[i]) {
            return static_cast<int>(i);
        }
    }
    return 11;
}

bool elements_for_channel_config(int channel_config, std::vector<ElementType> &elements) {
    using enum ElementType;
    switch (channel_config) {
    case 1:
        elements = {SCE};
        return true;
    case 2:
        elements = {CPE};
        return true;
    case 3:
        elements = {SCE, CPE};
        return true;
    case 4:
        elements = {SCE, CPE, SCE};
        return true;
    case 5:
        elements = {SCE, CPE, CPE};
        return true;
    case 6:
        elements = {SCE, CPE, CPE, LFE};
        return true;
    case 7:
        elements = {SCE, CPE, CPE, CPE, LFE};
        return true;
    default:
        elements.clear();
        return false;
    }
}

int parse_program_config(BitReader &br, std::vector<ElementType> &elements, int &sampling_index) {
    br.skip(4);
    br.skip(2);
    sampling_index = static_cast<int>(br.read(4));
    const int num_front = static_cast<int>(br.read(4));
    const int num_side = static_cast<int>(br.read(4));
    const int num_back = static_cast<int>(br.read(4));
    const int num_lfe = static_cast<int>(br.read(2));
    const int num_assoc = static_cast<int>(br.read(3));
    const int num_cc = static_cast<int>(br.read(4));
    if (br.read_bit()) {
        br.skip(4);
    }
    if (br.read_bit()) {
        br.skip(4);
    }
    if (br.read_bit()) {
        br.skip(3);
    }
    std::vector<ElementType> list;
    for (int i = 0; i < num_front + num_side + num_back; ++i) {
        const bool is_cpe = br.read_bit();
        br.skip(4);
        list.push_back(is_cpe ? ElementType::CPE : ElementType::SCE);
    }
    for (int i = 0; i < num_lfe; ++i) {
        br.skip(4);
        list.push_back(ElementType::LFE);
    }
    br.skip(static_cast<std::size_t>(num_assoc) * 4);
    br.skip(static_cast<std::size_t>(num_cc) * 5);
    br.align();
    const int comment_bytes = static_cast<int>(br.read(8));
    br.skip(static_cast<std::size_t>(comment_bytes) * 8);
    if (br.overrun()) {
        return ERROR_INVALIDDATA;
    }
    elements = std::move(list);
    return 0;
}

int parse_audio_specific_config(const std::uint8_t *data, std::size_t size, StreamConfig &config) {
    BitReader br(data, size);
    StreamConfig out;
    out.object_type = read_object_type(br);
    int ret = read_sampling(br, out.sampling_index, out.sample_rate);
    if (ret < 0) {
        return ret;
    }
    out.channel_config = static_cast<int>(br.read(4));
    if (out.object_type == object_type_sbr || out.object_type == object_type_ps) {
        int ext_index = 0;
        int ext_rate = 0;
        ret = read_sampling(br, ext_index, ext_rate);
        if (ret < 0) {
            return ret;
        }
        out.object_type = read_object_type(br);
    }
    if (br.overrun()) {
        return ERROR_INVALIDDATA;
    }
    if (out.object_type != object_type_lc) {
        return ERROR_PATCHWELCOME;
    }
    if (br.read_bit()) {
        return ERROR_PATCHWELCOME;
    }
    if (br.read_bit()) {
        br.skip(14);
    }
    br.skip(1);
    if (out.channel_config == 0) {
        int pce_index = 0;
        ret = parse_program_config(br, out.elements, pce_index);
        if (ret < 0) {
            return ret;
        }
    } else if (!elements_for_channel_config(out.channel_config, out.elements)) {
        return ERROR_PATCHWELCOME;
    }
    if (br.overrun()) {
        return ERROR_INVALIDDATA;
    }
    const int channels = count_channels(out.elements);
    if (channels <= 0 || channels > 8) {
        return ERROR_PATCHWELCOME;
    }
    config = std::move(out);
    return 0;
}

bool is_adts_sync(const std::uint8_t *data, std::size_t size) {
    return size >= 7 && data[0] == 0xff && (data[1] & 0xf6) == 0xf0;
}

int parse_adts_header(const std::uint8_t *data, std::size_t size, AdtsHeader &header) {
    if (!is_adts_sync(data, size)) {
        return ERROR_INVALIDDATA;
    }
    BitReader br(data, size);
    br.skip(12);
    br.skip(1);
    br.skip(2);
    AdtsHeader h;
    h.protection_absent = br.read_bit();
    h.object_type = static_cast<int>(br.read(2)) + 1;
    h.sampling_index = static_cast<int>(br.read(4));
    br.skip(1);
    h.channel_config = static_cast<int>(br.read(3));
    br.skip(4);
    h.frame_length = static_cast<int>(br.read(13));
    br.skip(11);
    h.num_blocks = static_cast<int>(br.read(2)) + 1;
    h.header_length = 7;
    if (!h.protection_absent) {
        h.header_length += 2 + (h.num_blocks > 1 ? 2 * (h.num_blocks - 1) : 0);
    }
    if (h.sampling_index >= static_cast<int>(sampling_rates.size())) {
        return ERROR_INVALIDDATA;
    }
    if (h.frame_length < h.header_length) {
        return ERROR_INVALIDDATA;
    }
    header = h;
    return 0;
}

}
