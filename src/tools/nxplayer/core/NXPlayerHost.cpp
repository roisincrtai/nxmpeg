#include "NXPlayerHost.hpp"

#include "config.hpp"
#include "player.hpp"

#include "libnxcodec/codec.hpp"
#include "libnxformat/nxformat.hpp"
#include "libnxutil/error.hpp"
#include "libnxutil/plugin.hpp"

#include <algorithm>
#include <cstring>
#include <string>

struct NXPlayerHost::State {
    nxplayer::Player player;
};

namespace {

nxplayer::Config &config() {
    static nxplayer::Config instance;
    return instance;
}

std::size_t copy_text(const std::string &text, char *out, std::size_t capacity) {
    if (out != nullptr && capacity > 0) {
        const std::size_t n = std::min(capacity - 1, text.size());
        std::memcpy(out, text.data(), n);
        out[n] = 0;
    }
    return text.size();
}

}

NXPlayerHost NXPlayerHost::create() {
    NXPlayerHost host;
    host.state_ = std::make_shared<State>();
    return host;
}

int NXPlayerHost::load_plugins(const char *directory) {
    return directory == nullptr ? 0 : nx::load_plugins(directory);
}

std::size_t NXPlayerHost::copy_error_string(int error, char *out, std::size_t capacity) {
    return copy_text(nx::err2str(error), out, capacity);
}

std::size_t NXPlayerHost::copy_formats(char *out, std::size_t capacity) {
    std::string text;
    for (const nx::InputFormat *f : nx::demuxer_iterate()) {
        if (!text.empty()) {
            text += ", ";
        }
        text += f->name;
    }
    text += " (decoders: ";
    bool first = true;
    for (const nx::Codec *c : nx::codec_iterate()) {
        text += first ? "" : ", ";
        text += c->name;
        first = false;
    }
    text += ")";
    return copy_text(text, out, capacity);
}

int NXPlayerHost::load_config(const char *path) {
    return path == nullptr ? nx::ERROR_EINVAL : config().load(path);
}

std::size_t NXPlayerHost::copy_config_error(char *out, std::size_t capacity) {
    return copy_text(config().error(), out, capacity);
}

std::size_t NXPlayerHost::copy_binding(const char *key, char *out, std::size_t capacity) {
    return copy_text(key == nullptr ? std::string() : config().command(key), out, capacity);
}

int NXPlayerHost::open(const char *path) const {
    return path == nullptr ? nx::ERROR_EINVAL : state_->player.open(path);
}

int NXPlayerHost::add_subtitles(const char *path) const {
    return path == nullptr ? nx::ERROR_EINVAL : state_->player.add_subtitles(path);
}

void NXPlayerHost::close() const {
    state_->player.close();
}

int NXPlayerHost::width() const {
    return state_->player.video_width();
}

int NXPlayerHost::height() const {
    return state_->player.video_height();
}

double NXPlayerHost::duration() const {
    return state_->player.duration();
}

double NXPlayerHost::clock() const {
    return state_->player.clock();
}

bool NXPlayerHost::has_audio() const {
    return state_->player.has_audio();
}

bool NXPlayerHost::finished() const {
    return state_->player.finished();
}

bool NXPlayerHost::paused() const {
    return state_->player.paused();
}

void NXPlayerHost::set_paused(bool paused) const {
    state_->player.set_paused(paused);
}

void NXPlayerHost::seek(double delta) const {
    state_->player.seek(delta);
}

int NXPlayerHost::render_audio(float *out, int frames) const {
    return out == nullptr ? 0 : state_->player.render_audio(out, frames);
}

CVPixelBufferRef NXPlayerHost::copy_video_frame() const {
    std::shared_ptr<void> picture = state_->player.fetch_video();
    if (!picture) {
        return nullptr;
    }
    auto *buffer = static_cast<CVPixelBufferRef>(picture.get());
    CVPixelBufferRetain(buffer);
    return buffer;
}

std::size_t NXPlayerHost::copy_caption(double time, char *out, std::size_t capacity) const {
    return copy_text(state_->player.caption(time), out, capacity);
}

std::size_t NXPlayerHost::copy_description(char *out, std::size_t capacity) const {
    return copy_text(state_->player.description(), out, capacity);
}

int NXPlayerHost::audio_rate() {
    return nxplayer::Player::kAudioRate;
}

int NXPlayerHost::audio_channels() {
    return nxplayer::Player::kAudioChannels;
}
