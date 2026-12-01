#pragma once

#include "libnxcodec/codec_id.hpp"
#include "libnxutil/nxutil.hpp"

#include <string_view>

namespace nx {

constexpr int CODEC_PROP_INTRA_ONLY = 1 << 0;
constexpr int CODEC_PROP_LOSSY = 1 << 1;
constexpr int CODEC_PROP_LOSSLESS = 1 << 2;
constexpr int CODEC_PROP_BITMAP_SUB = 1 << 16;
constexpr int CODEC_PROP_TEXT_SUB = 1 << 17;

struct CodecDescriptor {
    CodecID id = CodecID::NONE;
    MediaType type = MediaType::UNKNOWN;
    std::string_view name;
    std::string_view long_name;
    int props = 0;
};

const CodecDescriptor *codec_descriptor_get(CodecID id);
const CodecDescriptor *codec_descriptor_get_by_name(std::string_view name);
std::string_view codec_get_name(CodecID id);
MediaType codec_get_type(CodecID id);

}
