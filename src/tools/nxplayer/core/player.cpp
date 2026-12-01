#include "player.hpp"

#include "libnxutil/error.hpp"
#include "libnxutil/hwcontext.hpp"
#include "libnxutil/hwcontext_videotoolbox.hpp"

#include <CoreVideo/CoreVideo.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <sstream>

namespace nxplayer {

namespace {

constexpr std::size_t kMaxPictures = 6;
constexpr std::size_t kMaxPicturesAhead = 240;
constexpr std::size_t kMaxSamples = Player::kAudioRate * Player::kAudioChannels * 2;

double now_seconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

double to_seconds(std::int64_t ts, nx::Rational tb) {
    if (ts == nx::NOPTS_VALUE || tb.den == 0) {
        return 0.0;
    }
    return static_cast<double>(ts) * nx::q2d(tb);
}

}

Player::~Player() {
    close();
}

std::unique_ptr<nx::CodecContext> Player::open_codec(const nx::Stream &st, bool hardware) const {
    const nx::Codec *codec = nx::find_decoder(st.codecpar.codec_id);
    if (codec == nullptr) {
        return nullptr;
    }
    auto ctx = nx::CodecContext::alloc_context3(codec);
    nx::parameters_to_context(*ctx, st.codecpar);
    ctx->pkt_timebase = st.time_base;
    for (int i = 0; hardware; ++i) {
        const nx::CodecHWConfig *config = nx::codec_get_hw_config(codec, i);
        if (config == nullptr) {
            break;
        }
        std::shared_ptr<nx::HWDeviceContext> device;
        if ((config->methods & nx::CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) == 0 ||
            nx::hwdevice_ctx_create(device, config->device_type) < 0) {
            continue;
        }
        ctx->hw_device_ctx = device;
        ctx->hw_frames_ctx = nx::hwframe_ctx_alloc(device);
        ctx->hw_frames_ctx->sw_format = nx::PixelFormat::BGRA;
        break;
    }
    if (ctx->open2() < 0) {
        return nullptr;
    }
    return ctx;
}

std::shared_ptr<void> Player::upload_picture(const nx::Frame &bgra) {
    if (!pool_ || pool_width_ != bgra.width || pool_height_ != bgra.height) {
        pool_.reset();
        const void *keys[] = {kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey,
                              kCVPixelBufferIOSurfacePropertiesKey, kCVPixelBufferMetalCompatibilityKey};
        const std::int32_t format = kCVPixelFormatType_32BGRA;
        CFNumberRef format_number = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &format);
        CFNumberRef width = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &bgra.width);
        CFNumberRef height = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &bgra.height);
        CFDictionaryRef surface = CFDictionaryCreate(kCFAllocatorDefault, nullptr, nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                                     &kCFTypeDictionaryValueCallBacks);
        const void *values[] = {format_number, width, height, surface, kCFBooleanTrue};
        CFDictionaryRef attributes = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 5, &kCFTypeDictionaryKeyCallBacks,
                                                        &kCFTypeDictionaryValueCallBacks);
        CVPixelBufferPoolRef pool = nullptr;
        CVPixelBufferPoolCreate(kCFAllocatorDefault, nullptr, attributes, &pool);
        CFRelease(attributes);
        CFRelease(surface);
        CFRelease(height);
        CFRelease(width);
        CFRelease(format_number);
        if (pool == nullptr) {
            return nullptr;
        }
        pool_ = std::shared_ptr<void>(pool, [](void *p) { CVPixelBufferPoolRelease(static_cast<CVPixelBufferPoolRef>(p)); });
        pool_width_ = bgra.width;
        pool_height_ = bgra.height;
    }
    CVPixelBufferRef buffer = nullptr;
    if (CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, static_cast<CVPixelBufferPoolRef>(pool_.get()), &buffer) !=
        kCVReturnSuccess) {
        return nullptr;
    }
    std::shared_ptr<void> picture = nx::videotoolbox_retain_pixel_buffer(buffer);
    CVPixelBufferRelease(buffer);
    CVPixelBufferLockBaseAddress(buffer, 0);
    auto *base = static_cast<std::uint8_t *>(CVPixelBufferGetBaseAddress(buffer));
    const std::size_t stride = CVPixelBufferGetBytesPerRow(buffer);
    for (int y = 0; y < bgra.height; ++y) {
        std::memcpy(base + static_cast<std::size_t>(y) * stride, bgra.data[0].data() + static_cast<std::size_t>(y) * bgra.linesize[0],
                    static_cast<std::size_t>(bgra.width) * 4);
    }
    CVPixelBufferUnlockBaseAddress(buffer, 0);
    return picture;
}

int Player::open(const std::string &path) {
    close();
    int ret = nx::FormatContext::open_input(fmt_, path);
    if (ret < 0) {
        return ret;
    }
    fmt_->find_stream_info();
    duration_ = fmt_->duration == nx::NOPTS_VALUE ? 0.0 : static_cast<double>(fmt_->duration) / nx::TIME_BASE;
    video_index_ = fmt_->find_best_stream(nx::MediaType::VIDEO);
    audio_index_ = fmt_->find_best_stream(nx::MediaType::AUDIO);
    sub_index_ = fmt_->find_best_stream(nx::MediaType::SUBTITLE);
    if (video_index_ >= 0) {
        video_dec_ = open_codec(*fmt_->streams[static_cast<std::size_t>(video_index_)], true);
        if (!video_dec_) {
            video_index_ = -1;
        } else {
            video_width_ = video_dec_->width;
            video_height_ = video_dec_->height;
        }
    }
    if (audio_index_ >= 0) {
        audio_dec_ = open_codec(*fmt_->streams[static_cast<std::size_t>(audio_index_)], false);
        if (!audio_dec_) {
            audio_index_ = -1;
        }
    }
    if (sub_index_ >= 0) {
        sub_dec_ = open_codec(*fmt_->streams[static_cast<std::size_t>(sub_index_)], false);
        if (!sub_dec_) {
            sub_index_ = -1;
        }
    }
    if (video_index_ < 0 && audio_index_ < 0) {
        fmt_.reset();
        return nx::ERROR_DECODER_NOT_FOUND;
    }
    const std::filesystem::path sidecar = std::filesystem::path(path).replace_extension(".srt");
    std::error_code ec;
    if (sub_index_ < 0 && std::filesystem::exists(sidecar, ec)) {
        add_subtitles(sidecar.string());
    }
    stop_ = false;
    demux_done_ = false;
    paused_ = false;
    {
        std::lock_guard lock(clock_mutex_);
        wall_base_ = 0.0;
        wall_start_ = now_seconds();
        pause_started_ = -1.0;
    }
    thread_ = std::thread([this] { demux_loop(); });
    return 0;
}

int Player::load_captions(const std::string &path, std::vector<Caption> &out) {
    std::unique_ptr<nx::FormatContext> fmt;
    int ret = nx::FormatContext::open_input(fmt, path);
    if (ret < 0) {
        return ret;
    }
    const int index = fmt->find_best_stream(nx::MediaType::SUBTITLE);
    if (index < 0) {
        return nx::ERROR_STREAM_NOT_FOUND;
    }
    const nx::Stream &st = *fmt->streams[static_cast<std::size_t>(index)];
    const nx::Codec *codec = nx::find_decoder(st.codecpar.codec_id);
    if (codec == nullptr) {
        return nx::ERROR_DECODER_NOT_FOUND;
    }
    auto dec = nx::CodecContext::alloc_context3(codec);
    nx::parameters_to_context(*dec, st.codecpar);
    dec->pkt_timebase = st.time_base;
    if ((ret = dec->open2()) < 0) {
        return ret;
    }
    nx::Packet pkt;
    while (fmt->read_frame(pkt) >= 0) {
        if (pkt.stream_index != index) {
            continue;
        }
        nx::Subtitle sub;
        int got = 0;
        if (dec->decode_subtitle2(sub, got, pkt) >= 0 && got) {
            const double start = static_cast<double>(sub.pts) / nx::TIME_BASE + sub.start_display_time / 1000.0;
            const double end = static_cast<double>(sub.pts) / nx::TIME_BASE + sub.end_display_time / 1000.0;
            for (const auto &rect : sub.rects) {
                if (rect.type == nx::SubtitleType::TEXT || rect.type == nx::SubtitleType::ASS) {
                    out.push_back({start, end, rect.type == nx::SubtitleType::TEXT ? rect.text : rect.ass});
                }
            }
        }
    }
    return 0;
}

int Player::add_subtitles(const std::string &path) {
    std::vector<Caption> loaded;
    const int ret = load_captions(path, loaded);
    if (ret < 0) {
        return ret;
    }
    std::lock_guard lock(mutex_);
    captions_ = std::move(loaded);
    return static_cast<int>(captions_.size());
}

void Player::close() {
    stop_ = true;
    space_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
    std::lock_guard lock(mutex_);
    pictures_.clear();
    samples_.clear();
    captions_.clear();
    caption_keys_.clear();
    seek_request_ = false;
    seek_position_ = 0.0;
    skip_until_ = -1.0;
    show_next_ = false;
    audio_start_ = -1.0;
    samples_played_ = 0;
    last_shown_pts_ = -1.0;
    video_dec_.reset();
    audio_dec_.reset();
    sub_dec_.reset();
    scaler_.reset();
    resampler_.reset();
    pool_.reset();
    pool_width_ = pool_height_ = 0;
    hardware_decoding_ = false;
    fmt_.reset();
    video_index_ = audio_index_ = sub_index_ = -1;
    video_width_ = video_height_ = 0;
    duration_ = 0.0;
}

std::string Player::description() const {
    if (!fmt_) {
        return {};
    }
    std::string info;
    nx::dump_format(*fmt_, info);
    if (video_dec_) {
        info += "\nVideo decoding: ";
        info += video_dec_->codec->name;
        info += hardware_decoding_.load() ? " on the VideoToolbox hardware decoder\n" : " on the CPU\n";
    }
    return info;
}

bool Player::finished() const {
    std::lock_guard lock(mutex_);
    return demux_done_ && pictures_.empty() && samples_.empty();
}

void Player::set_paused(bool paused) {
    std::lock_guard lock(clock_mutex_);
    if (paused == paused_.load()) {
        return;
    }
    const double now = now_seconds();
    if (paused) {
        pause_started_ = now;
    } else if (pause_started_ >= 0.0) {
        wall_start_ += now - pause_started_;
        pause_started_ = -1.0;
    }
    paused_ = paused;
}

double Player::clock() const {
    double wall = 0.0;
    {
        std::lock_guard lock(clock_mutex_);
        if (wall_start_ >= 0.0) {
            const double reference = pause_started_ >= 0.0 ? pause_started_ : now_seconds();
            wall = wall_base_ + reference - wall_start_;
        }
    }
    if (audio_index_ < 0) {
        return wall;
    }
    std::lock_guard lock(mutex_);
    if (audio_start_ < 0.0) {
        return demux_done_ ? wall : seek_position_;
    }
    const double audio = audio_start_ + static_cast<double>(samples_played_) / kAudioRate;
    if (demux_done_ && samples_.empty()) {
        return std::max(audio, wall);
    }
    return audio;
}

int Player::render_audio(float *out, int frames) {
    const int wanted = frames * kAudioChannels;
    int copied = 0;
    {
        std::lock_guard lock(mutex_);
        if (!paused_.load()) {
            copied = std::min<int>(wanted, static_cast<int>(samples_.size()));
            std::copy(samples_.begin(), samples_.begin() + copied, out);
            samples_.erase(samples_.begin(), samples_.begin() + copied);
            samples_played_ += copied / kAudioChannels;
        }
    }
    std::fill(out + copied, out + wanted, 0.0f);
    space_.notify_all();
    return copied / kAudioChannels;
}

std::shared_ptr<void> Player::fetch_video() {
    const double now = clock();
    std::unique_lock lock(mutex_);
    std::shared_ptr<void> shown;
    while (!pictures_.empty()) {
        VideoPicture &front = pictures_.front();
        const bool due = show_next_ || front.pts <= now + 0.005;
        show_next_ = false;
        const bool next_due = pictures_.size() > 1 && pictures_[1].pts <= now;
        if (!due) {
            break;
        }
        if (next_due) {
            pictures_.pop_front();
            continue;
        }
        shown = std::move(front.buffer);
        video_width_ = front.width;
        video_height_ = front.height;
        last_shown_pts_ = front.pts;
        pictures_.pop_front();
        break;
    }
    lock.unlock();
    if (shown) {
        space_.notify_all();
    }
    return shown;
}

std::string Player::caption(double time) const {
    std::lock_guard lock(mutex_);
    std::string text;
    for (const auto &c : captions_) {
        if (time >= c.start && time < c.end) {
            if (!text.empty()) {
                text += '\n';
            }
            text += c.text;
        }
    }
    return text;
}

void Player::decode_video(const nx::Packet &pkt) {
    if (video_dec_->send_packet(&pkt) < 0) {
        return;
    }
    nx::Frame frame;
    while (video_dec_->receive_frame(frame) >= 0) {
        const auto format = static_cast<nx::PixelFormat>(frame.format);
        VideoPicture picture;
        picture.pts = to_seconds(frame.pts, fmt_->streams[static_cast<std::size_t>(video_index_)]->time_base);
        picture.width = frame.width;
        picture.height = frame.height;
        if (skip_until_ >= 0.0 && picture.pts < skip_until_ - 0.001) {
            continue;
        }
        CVPixelBufferRef surface = nx::videotoolbox_pixel_buffer(frame);
        if (surface != nullptr && CVPixelBufferGetPixelFormatType(surface) == kCVPixelFormatType_32BGRA) {
            hardware_decoding_ = true;
            picture.buffer = frame.hw_surface;
        } else {
            nx::Frame software;
            const nx::Frame *source = &frame;
            if (nx::pix_fmt_is_hwaccel(format)) {
                if (nx::hwframe_transfer_data(software, frame) < 0) {
                    continue;
                }
                source = &software;
            }
            const auto source_format = static_cast<nx::PixelFormat>(source->format);
            if (!scaler_) {
                scaler_ = nx::ScaleContext::get_context(source->width, source->height, source_format, source->width, source->height,
                                                        nx::PixelFormat::BGRA, nx::SCALE_POINT);
                if (!scaler_) {
                    return;
                }
            }
            nx::Frame bgra;
            if (scaler_->scale_frame(bgra, *source) < 0) {
                continue;
            }
            picture.buffer = upload_picture(bgra);
            if (!picture.buffer) {
                continue;
            }
        }
        std::unique_lock lock(mutex_);
        space_.wait(lock, [this] {
            const bool audio_starving = audio_index_ >= 0 && samples_.size() < kAudioRate * kAudioChannels / 2;
            return stop_.load() || seek_request_.load() || pictures_.size() < kMaxPictures ||
                   (audio_starving && pictures_.size() < kMaxPicturesAhead);
        });
        if (stop_ || seek_request_) {
            return;
        }
        pictures_.push_back(std::move(picture));
    }
}

void Player::decode_audio(const nx::Packet *pkt) {
    if (audio_dec_->send_packet(pkt) < 0) {
        return;
    }
    nx::Frame frame;
    while (audio_dec_->receive_frame(frame) >= 0) {
        if (!resampler_) {
            resampler_ = nx::ResampleContext::alloc_set_opts2(nx::channel_layout_default(kAudioChannels), nx::SampleFormat::FLT,
                                                              kAudioRate, frame.ch_layout, static_cast<nx::SampleFormat>(frame.format),
                                                              frame.sample_rate);
            if (!resampler_ || resampler_->init() < 0) {
                resampler_.reset();
                return;
            }
        }
        nx::Frame out;
        const int produced = resampler_->convert_frame(out, &frame);
        if (produced <= 0) {
            continue;
        }
        const auto *data = reinterpret_cast<const float *>(out.data[0].data());
        const nx::Rational tb = frame.time_base.den != 0 ? frame.time_base : fmt_->streams[static_cast<std::size_t>(audio_index_)]->time_base;
        double pts = frame.pts == nx::NOPTS_VALUE ? -1.0 : to_seconds(frame.pts, tb);
        int offset = 0;
        if (skip_until_ >= 0.0 && pts >= 0.0) {
            if (pts + static_cast<double>(produced) / kAudioRate <= skip_until_) {
                continue;
            }
            if (pts < skip_until_) {
                offset = std::min(produced, static_cast<int>((skip_until_ - pts) * kAudioRate));
                pts = skip_until_;
            }
        }
        std::unique_lock lock(mutex_);
        space_.wait(lock, [this] {
            const bool video_starving = video_index_ >= 0 && pictures_.empty();
            return stop_.load() || seek_request_.load() || samples_.size() < kMaxSamples ||
                   (video_starving && samples_.size() < kMaxSamples * 4);
        });
        if (stop_ || seek_request_) {
            return;
        }
        if (audio_start_ < 0.0) {
            audio_start_ = pts < 0.0 ? seek_position_ : pts;
        }
        samples_.insert(samples_.end(), data + static_cast<std::ptrdiff_t>(offset) * kAudioChannels, data + produced * kAudioChannels);
    }
}

void Player::decode_subtitle(const nx::Packet &pkt) {
    nx::Subtitle sub;
    int got = 0;
    if (sub_dec_->decode_subtitle2(sub, got, pkt) < 0 || !got) {
        return;
    }
    const double base = static_cast<double>(sub.pts) / nx::TIME_BASE;
    std::lock_guard lock(mutex_);
    for (const auto &rect : sub.rects) {
        if (rect.type == nx::SubtitleType::TEXT || rect.type == nx::SubtitleType::ASS) {
            const std::string &text = rect.type == nx::SubtitleType::TEXT ? rect.text : rect.ass;
            if (!caption_keys_.insert({base + sub.start_display_time / 1000.0, text}).second) {
                continue;
            }
            captions_.push_back({base + sub.start_display_time / 1000.0, base + sub.end_display_time / 1000.0,
                                 rect.type == nx::SubtitleType::TEXT ? rect.text : rect.ass});
        }
    }
}

void Player::seek(double delta) {
    if (!fmt_) {
        return;
    }
    const double now = clock();
    {
        std::lock_guard lock(mutex_);
        double target = std::max(0.0, (seek_request_ ? seek_target_ : now) + delta);
        if (duration_ > 0.0) {
            target = std::min(target, std::max(0.0, duration_ - 1.0));
        }
        seek_target_ = target;
        seek_request_ = true;
    }
    space_.notify_all();
}

void Player::perform_seek() {
    double target = 0.0;
    {
        std::lock_guard lock(mutex_);
        target = seek_target_;
        seek_request_ = false;
    }
    const auto timestamp = static_cast<std::int64_t>(target * nx::TIME_BASE);
    if (fmt_->seek_frame(-1, timestamp, nx::SEEK_FLAG_BACKWARD) < 0) {
        return;
    }
    if (video_dec_) {
        video_dec_->flush_buffers();
    }
    if (audio_dec_) {
        audio_dec_->flush_buffers();
    }
    if (sub_dec_) {
        sub_dec_->flush_buffers();
    }
    resampler_.reset();
    skip_until_ = target;
    {
        std::lock_guard lock(mutex_);
        pictures_.clear();
        samples_.clear();
        audio_start_ = -1.0;
        samples_played_ = 0;
        seek_position_ = target;
        show_next_ = true;
        demux_done_ = false;
    }
    {
        std::lock_guard lock(clock_mutex_);
        const double now = now_seconds();
        wall_base_ = target;
        wall_start_ = now;
        if (pause_started_ >= 0.0) {
            pause_started_ = now;
        }
    }
    space_.notify_all();
}

void Player::demux_loop() {
    nx::Packet pkt;
    bool eof = false;
    while (!stop_) {
        if (seek_request_) {
            perform_seek();
            eof = false;
            continue;
        }
        if (eof) {
            std::unique_lock lock(mutex_);
            space_.wait_for(lock, std::chrono::milliseconds(100), [this] { return stop_.load() || seek_request_.load(); });
            continue;
        }
        if (fmt_->read_frame(pkt) < 0) {
            if (video_dec_) {
                decode_video(nx::Packet{});
            }
            if (audio_dec_) {
                decode_audio(nullptr);
            }
            demux_done_ = true;
            eof = true;
            continue;
        }
        if (pkt.stream_index == video_index_) {
            decode_video(pkt);
        } else if (pkt.stream_index == audio_index_) {
            decode_audio(&pkt);
        } else if (pkt.stream_index == sub_index_) {
            decode_subtitle(pkt);
        }
    }
}

}
