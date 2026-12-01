#pragma once

#include "libnxcodec/codec_id.hpp"
#include "libnxutil/hwcontext.hpp"
#include "libnxutil/nxutil.hpp"
#include "libnxutil/pixfmt.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nx {

constexpr int CODEC_CAP_DELAY = 1 << 5;
constexpr int CODEC_CAP_DR1 = 1 << 1;

constexpr int CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX = 0x01;
constexpr int CODEC_HW_CONFIG_METHOD_HW_FRAMES_CTX = 0x02;

struct CodecHWConfig {
    PixelFormat pix_fmt = PixelFormat::NONE;
    int methods = 0;
    HWDeviceType device_type = HWDeviceType::NONE;
};

class CodecImpl;

struct Codec {
    std::string name;
    std::string long_name;
    MediaType type = MediaType::UNKNOWN;
    CodecID id = CodecID::NONE;
    int capabilities = 0;
    std::function<std::unique_ptr<CodecImpl>()> create;
    std::vector<CodecHWConfig> hw_configs;
};

void register_codec(Codec codec);
const Codec *find_decoder(CodecID id);
const Codec *find_decoder_by_name(const std::string &name);
std::vector<const Codec *> codec_iterate();
const CodecHWConfig *codec_get_hw_config(const Codec *codec, int index);

struct CodecRegistrar {
    explicit CodecRegistrar(Codec codec) { register_codec(std::move(codec)); }
};

}
