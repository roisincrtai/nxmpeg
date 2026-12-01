#pragma once

#include "libnxcodec/codec_id.hpp"

#include <cstdint>
#include <string>

namespace nx {

constexpr std::uint32_t MKTAG(char a, char b, char c, char d) {
    return static_cast<std::uint32_t>(static_cast<std::uint8_t>(a)) |
           static_cast<std::uint32_t>(static_cast<std::uint8_t>(b)) << 8 |
           static_cast<std::uint32_t>(static_cast<std::uint8_t>(c)) << 16 |
           static_cast<std::uint32_t>(static_cast<std::uint8_t>(d)) << 24;
}

struct CodecTag {
    CodecID id;
    std::uint32_t tag;
};

const CodecTag *riff_video_tags();
const CodecTag *riff_audio_tags();
CodecID codec_get_id(const CodecTag *tags, std::uint32_t tag);
CodecID wav_codec_get_id(std::uint32_t tag, int bits_per_coded_sample);
std::string fourcc2str(std::uint32_t tag);

}
