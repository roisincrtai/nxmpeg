#include "libnxformat/demux.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <numeric>

namespace nx {

namespace {

constexpr int kHeaderSize = 44;
constexpr std::uint32_t kMaxTracks = 256;
constexpr std::uint32_t kMaxDimension = 32767;
constexpr std::uint32_t kAudioStereo = 1u << 13;
constexpr std::uint32_t kAudioDct = 1u << 12;

std::uint32_t get32(const std::uint8_t *p) {
    return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 |
           static_cast<std::uint32_t>(p[2]) << 16 | static_cast<std::uint32_t>(p[3]) << 24;
}

bool known_revision(std::uint8_t revision) {
    return revision >= 'f' && revision <= 'i';
}

class BinkDemuxer final : public DemuxerImpl {
public:
    int read_header(FormatContext &s) override {
        IOContext &pb = *s.pb;
        base_ = pb.tell();
        std::uint8_t header[kHeaderSize];
        if (pb.read_exact(header, kHeaderSize) != kHeaderSize || std::memcmp(header, "BIK", 3) != 0 ||
            !known_revision(header[3])) {
            return ERROR_INVALIDDATA;
        }
        const std::uint32_t frames = get32(header + 8);
        const std::uint32_t width = get32(header + 20);
        const std::uint32_t height = get32(header + 24);
        std::uint32_t rate = get32(header + 28);
        std::uint32_t scale = get32(header + 32);
        const std::uint32_t tracks = get32(header + 40);
        if (width == 0 || height == 0 || width > kMaxDimension || height > kMaxDimension || rate == 0 || scale == 0 ||
            tracks > kMaxTracks) {
            return ERROR_INVALIDDATA;
        }
        const std::int64_t index_start = base_ + kHeaderSize + static_cast<std::int64_t>(tracks) * 12;
        if (frames == 0 || index_start + (static_cast<std::int64_t>(frames) + 1) * 4 > pb.size()) {
            return ERROR_INVALIDDATA;
        }
        const std::uint32_t divisor = std::gcd(rate, scale);
        rate /= divisor;
        scale /= divisor;
        constexpr std::uint32_t limit = std::numeric_limits<int>::max();
        if (rate > limit || scale > limit) {
            return ERROR_INVALIDDATA;
        }

        Stream *video = s.new_stream();
        video->time_base = {static_cast<int>(scale), static_cast<int>(rate)};
        video->avg_frame_rate = {static_cast<int>(rate), static_cast<int>(scale)};
        video->start_time = 0;
        video->duration = frames;
        video->nb_frames = frames;
        CodecParameters &par = video->codecpar;
        par.codec_type = MediaType::VIDEO;
        par.codec_id = CodecID::BINKVIDEO;
        par.codec_tag = get32(header);
        par.width = static_cast<int>(width);
        par.height = static_cast<int>(height);
        par.framerate = video->avg_frame_rate;
        par.extradata.assign(header + 36, header + 40);

        std::vector<std::uint8_t> info(static_cast<std::size_t>(tracks) * 12);
        if (pb.read_exact(info.data(), static_cast<int>(info.size())) != static_cast<int>(info.size())) {
            return ERROR_INVALIDDATA;
        }
        for (std::uint32_t i = 0; i < tracks; ++i) {
            const std::uint32_t format = get32(info.data() + (tracks + i) * 4);
            const int sample_rate = static_cast<int>(format & 0xffff);
            const std::uint32_t flags = format >> 16;
            if (sample_rate == 0) {
                return ERROR_INVALIDDATA;
            }
            Stream *audio = s.new_stream();
            audio->id = static_cast<int>(get32(info.data() + (2 * tracks + i) * 4));
            audio->time_base = {1, sample_rate};
            audio->start_time = 0;
            audio->codecpar.codec_type = MediaType::AUDIO;
            audio->codecpar.codec_id = flags & kAudioDct ? CodecID::BINKAUDIO_DCT : CodecID::BINKAUDIO_RDFT;
            audio->codecpar.codec_tag = par.codec_tag;
            audio->codecpar.sample_rate = sample_rate;
            audio->codecpar.ch_layout = channel_layout_default(flags & kAudioStereo ? 2 : 1);
            tracks_.push_back({audio->codecpar.ch_layout.nb_channels * 2, 0, {0}});
        }

        std::vector<std::uint8_t> index((static_cast<std::size_t>(frames) + 1) * 4);
        if (pb.read_exact(index.data(), static_cast<int>(index.size())) != static_cast<int>(index.size())) {
            return ERROR_INVALIDDATA;
        }
        const std::int64_t first = pb.tell();
        std::int64_t previous = first;
        frames_.resize(static_cast<std::size_t>(frames) + 1);
        for (std::size_t i = 0; i < frames_.size(); ++i) {
            const std::uint32_t entry = get32(index.data() + i * 4);
            frames_[i].pos = base_ + (entry & ~1u);
            frames_[i].key = (entry & 1) != 0;
            if (frames_[i].pos < previous) {
                return ERROR_INVALIDDATA;
            }
            previous = frames_[i].pos;
        }
        frames_[0].key = true;
        s.find_stream_info();
        return 0;
    }

    int read_packet(FormatContext &s, Packet &pkt) override {
        IOContext &pb = *s.pb;
        while (true) {
            if (frame_ + 1 >= frames_.size()) {
                return ERROR_EOF;
            }
            const std::int64_t end = std::min(frames_[frame_ + 1].pos, pb.size());
            if (part_ == 0) {
                pos_ = frames_[frame_].pos;
            }
            if (part_ < tracks_.size()) {
                const std::size_t index = part_++;
                Track &track = tracks_[index];
                const AudioPart part = audio_part(pb, pos_, end);
                pos_ = part.next;
                learn(track, frame_, part.bytes);
                if (part.size == 0 || frame_ < track.first) {
                    continue;
                }
                const int size = static_cast<int>(part.size);
                pkt.data.resize(part.size);
                if (pb.seek(part.pos, SEEK_SET) < 0 || pb.read_exact(pkt.data.data(), size) != size) {
                    return ERROR_EOF;
                }
                pkt.stream_index = static_cast<int>(index) + 1;
                pkt.pos = part.pos;
                pkt.pts = pkt.dts = track.samples[frame_];
                pkt.duration = part.bytes / track.sample_size;
                pkt.flags |= PKT_FLAG_KEY;
                return 0;
            }
            const std::size_t frame = frame_++;
            part_ = 0;
            if (frame < first_video_) {
                continue;
            }
            const int size = static_cast<int>(std::max<std::int64_t>(0, end - pos_));
            if (size == 0) {
                continue;
            }
            pkt.data.resize(static_cast<std::size_t>(size));
            if (pb.seek(pos_, SEEK_SET) < 0 || pb.read_exact(pkt.data.data(), size) != size) {
                return ERROR_EOF;
            }
            pkt.stream_index = 0;
            pkt.pos = pos_;
            pkt.pts = pkt.dts = static_cast<std::int64_t>(frame);
            pkt.duration = 1;
            if (frames_[frame].key) {
                pkt.flags |= PKT_FLAG_KEY;
            }
            return 0;
        }
    }

    int read_seek(FormatContext &s, int stream_index, std::int64_t timestamp, int flags) override {
        if (stream_index >= static_cast<int>(s.streams.size())) {
            return ERROR_EINVAL;
        }
        const Rational video_base = s.streams[0]->time_base;
        const Rational from =
            stream_index < 0 ? TIME_BASE_Q : s.streams[static_cast<std::size_t>(stream_index)]->time_base;
        const std::int64_t last = static_cast<std::int64_t>(frames_.size()) - 2;
        const std::int64_t wanted = std::clamp<std::int64_t>(rescale_q(timestamp, from, video_base), 0, last);
        std::size_t target = static_cast<std::size_t>(wanted);
        if (!(flags & SEEK_FLAG_ANY)) {
            while (!frames_[target].key) {
                --target;
            }
            if (!(flags & SEEK_FLAG_BACKWARD) && target < static_cast<std::size_t>(wanted)) {
                std::size_t next = static_cast<std::size_t>(wanted);
                while (next < static_cast<std::size_t>(last) && !frames_[next].key) {
                    ++next;
                }
                if (frames_[next].key) {
                    target = next;
                }
            }
        }
        std::size_t start = target;
        for (std::size_t i = 0; i < tracks_.size(); ++i) {
            Track &track = tracks_[i];
            learn_until(*s.pb, target);
            const std::int64_t time =
                rescale_q(static_cast<std::int64_t>(target), video_base, s.streams[i + 1]->time_base);
            const auto known = track.samples.begin() + static_cast<std::ptrdiff_t>(target) + 1;
            const auto after = std::upper_bound(track.samples.begin(), known, time);
            track.first = static_cast<std::size_t>(std::max<std::ptrdiff_t>(after - track.samples.begin(), 1) - 1);
            start = std::min(start, track.first);
        }
        first_video_ = target;
        frame_ = start;
        part_ = 0;
        return 0;
    }

private:
    struct FrameEntry {
        std::int64_t pos = 0;
        bool key = false;
    };

    struct Track {
        int sample_size = 2;
        std::size_t first = 0;
        std::vector<std::int64_t> samples;
    };

    struct AudioPart {
        std::int64_t pos = 0;
        std::int64_t next = 0;
        std::uint32_t size = 0;
        std::uint32_t bytes = 0;
    };

    static AudioPart audio_part(IOContext &pb, std::int64_t pos, std::int64_t end) {
        AudioPart part;
        part.pos = part.next = pos;
        if (pos + 4 > end || pb.seek(pos, SEEK_SET) < 0) {
            return part;
        }
        const std::uint32_t length = pb.rl32();
        part.pos = part.next = pos + 4;
        if (length > end - part.pos) {
            part.next = end;
            return part;
        }
        part.next += length;
        if (length > 4) {
            part.size = length;
            part.bytes = pb.rl32();
        }
        return part;
    }

    static void learn(Track &track, std::size_t frame, std::uint32_t bytes) {
        if (track.samples.size() == frame + 1) {
            track.samples.push_back(track.samples.back() + bytes / static_cast<std::uint32_t>(track.sample_size));
        }
    }

    void learn_until(IOContext &pb, std::size_t frame) {
        for (std::size_t f = tracks_[0].samples.size() - 1; f < frame; ++f) {
            std::int64_t pos = frames_[f].pos;
            const std::int64_t end = std::min(frames_[f + 1].pos, pb.size());
            for (Track &track : tracks_) {
                const AudioPart part = audio_part(pb, pos, end);
                pos = part.next;
                learn(track, f, part.bytes);
            }
        }
    }

    std::int64_t base_ = 0;
    std::int64_t pos_ = 0;
    std::vector<FrameEntry> frames_;
    std::vector<Track> tracks_;
    std::size_t frame_ = 0;
    std::size_t part_ = 0;
    std::size_t first_video_ = 0;
};

int bink_probe(const ProbeData &p) {
    if (p.buf.size() < kHeaderSize || std::memcmp(p.buf.data(), "BIK", 3) != 0 || !known_revision(p.buf[3])) {
        return 0;
    }
    const std::uint32_t frames = get32(p.buf.data() + 8);
    const std::uint32_t width = get32(p.buf.data() + 20);
    const std::uint32_t height = get32(p.buf.data() + 24);
    return frames != 0 && width != 0 && width <= kMaxDimension && height != 0 && height <= kMaxDimension ? PROBE_SCORE_MAX
                                                                                                         : 0;
}

const InputFormatRegistrar registrar{InputFormat{"bink", "Bink", "bik", "", 0, bink_probe,
                                                 [] { return std::make_unique<BinkDemuxer>(); }}};

}

}
