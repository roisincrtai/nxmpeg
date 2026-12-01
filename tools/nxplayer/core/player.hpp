#pragma once

#include "libnxcodec/nxcodec.hpp"
#include "libnxformat/nxformat.hpp"
#include "libnxresample/nxresample.hpp"
#include "libnxscale/nxscale.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <set>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace nxplayer {

struct VideoPicture {
    double pts = 0.0;
    int width = 0;
    int height = 0;
    std::shared_ptr<void> buffer;
};

struct Caption {
    double start = 0.0;
    double end = 0.0;
    std::string text;
};

class Player {
public:
    static constexpr int kAudioRate = 48000;
    static constexpr int kAudioChannels = 2;

    Player() = default;
    ~Player();

    int open(const std::string &path);
    int add_subtitles(const std::string &path);
    void close();

    std::string description() const;
    int video_width() const { return video_width_; }
    int video_height() const { return video_height_; }
    double duration() const { return duration_; }
    bool has_audio() const { return audio_index_ >= 0; }
    bool finished() const;

    void set_paused(bool paused);
    void seek(double delta);
    bool paused() const { return paused_.load(); }
    double clock() const;

    int render_audio(float *out, int frames);
    std::shared_ptr<void> fetch_video();
    bool hardware_decoding() const { return hardware_decoding_.load(); }
    std::string caption(double time) const;

private:
    void demux_loop();
    void perform_seek();
    void decode_video(const nx::Packet &pkt);
    void decode_audio(const nx::Packet *pkt);
    void decode_subtitle(const nx::Packet &pkt);
    std::unique_ptr<nx::CodecContext> open_codec(const nx::Stream &st, bool hardware) const;
    std::shared_ptr<void> upload_picture(const nx::Frame &bgra);
    static int load_captions(const std::string &path, std::vector<Caption> &out);

    std::unique_ptr<nx::FormatContext> fmt_;
    std::unique_ptr<nx::CodecContext> video_dec_;
    std::unique_ptr<nx::CodecContext> audio_dec_;
    std::unique_ptr<nx::CodecContext> sub_dec_;
    std::unique_ptr<nx::ScaleContext> scaler_;
    std::unique_ptr<nx::ResampleContext> resampler_;
    std::shared_ptr<void> pool_;
    int pool_width_ = 0;
    int pool_height_ = 0;
    std::atomic<bool> hardware_decoding_{false};
    int video_index_ = -1;
    int audio_index_ = -1;
    int sub_index_ = -1;
    int video_width_ = 0;
    int video_height_ = 0;
    double duration_ = 0.0;

    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> demux_done_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> seek_request_{false};
    double seek_target_ = 0.0;
    double seek_position_ = 0.0;
    double skip_until_ = -1.0;
    bool show_next_ = false;
    std::set<std::pair<double, std::string>> caption_keys_;

    mutable std::mutex mutex_;
    std::condition_variable space_;
    std::deque<VideoPicture> pictures_;
    std::deque<float> samples_;
    double audio_start_ = -1.0;
    std::int64_t samples_played_ = 0;
    std::vector<Caption> captions_;
    double last_shown_pts_ = -1.0;

    mutable std::mutex clock_mutex_;
    double wall_base_ = 0.0;
    double wall_start_ = -1.0;
    double pause_started_ = -1.0;
};

}
