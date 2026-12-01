#include "libnxcodec/codec.hpp"

#include <algorithm>
#include <deque>
#include <mutex>

namespace nx {

namespace {

std::mutex &registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::deque<Codec> &registry() {
    static std::deque<Codec> codecs;
    return codecs;
}

}

void register_codec(Codec codec) {
    std::lock_guard lock(registry_mutex());
    auto &codecs = registry();
    auto same = std::find_if(codecs.begin(), codecs.end(), [&](const Codec &c) { return c.name == codec.name; });
    if (same != codecs.end()) {
        *same = std::move(codec);
    } else {
        codecs.push_back(std::move(codec));
    }
}

const Codec *find_decoder(CodecID id) {
    std::lock_guard lock(registry_mutex());
    for (const auto &c : registry()) {
        if (c.id == id) {
            return &c;
        }
    }
    return nullptr;
}

const Codec *find_decoder_by_name(const std::string &name) {
    std::lock_guard lock(registry_mutex());
    for (const auto &c : registry()) {
        if (c.name == name) {
            return &c;
        }
    }
    return nullptr;
}

std::vector<const Codec *> codec_iterate() {
    std::lock_guard lock(registry_mutex());
    std::vector<const Codec *> list;
    for (const auto &c : registry()) {
        list.push_back(&c);
    }
    return list;
}

const CodecHWConfig *codec_get_hw_config(const Codec *codec, int index) {
    if (codec == nullptr || index < 0 || static_cast<std::size_t>(index) >= codec->hw_configs.size()) {
        return nullptr;
    }
    return &codec->hw_configs[static_cast<std::size_t>(index)];
}

}
