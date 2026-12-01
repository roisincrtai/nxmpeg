#pragma once

#include <CoreVideo/CoreVideo.h>

#include <cstddef>
#include <cstdint>
#include <memory>

class NXPlayerHost {
public:
    static NXPlayerHost create();
    static int load_plugins(const char *directory);
    static std::size_t copy_error_string(int error, char *out, std::size_t capacity);
    static std::size_t copy_formats(char *out, std::size_t capacity);
    static int load_config(const char *path);
    static std::size_t copy_config_error(char *out, std::size_t capacity);
    static std::size_t copy_binding(const char *key, char *out, std::size_t capacity);

    int open(const char *path) const;
    int add_subtitles(const char *path) const;
    void close() const;

    int width() const;
    int height() const;
    double duration() const;
    double clock() const;
    bool has_audio() const;
    bool finished() const;
    bool paused() const;
    void set_paused(bool paused) const;
    void seek(double delta) const;

    int render_audio(float *out, int frames) const;
    CVPixelBufferRef copy_video_frame() const CF_RETURNS_RETAINED __attribute__((swift_attr("import_unsafe")));
    std::size_t copy_caption(double time, char *out, std::size_t capacity) const;
    std::size_t copy_description(char *out, std::size_t capacity) const;

    static int audio_rate();
    static int audio_channels();

private:
    struct State;
    std::shared_ptr<State> state_;
};
