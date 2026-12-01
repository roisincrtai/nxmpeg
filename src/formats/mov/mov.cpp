#include "libnxformat/demux.hpp"
#include "libnxformat/riff.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace nx {

namespace {

constexpr std::uint32_t BE(char a, char b, char c, char d) {
    return static_cast<std::uint32_t>(static_cast<std::uint8_t>(a)) << 24 |
           static_cast<std::uint32_t>(static_cast<std::uint8_t>(b)) << 16 |
           static_cast<std::uint32_t>(static_cast<std::uint8_t>(c)) << 8 | static_cast<std::uint32_t>(static_cast<std::uint8_t>(d));
}

struct Sample {
    std::int64_t offset = 0;
    std::uint32_t size = 0;
    std::int64_t dts = 0;
    std::int64_t pts = 0;
    bool keyframe = false;
};

struct SampleToChunk {
    std::uint32_t first_chunk = 0;
    std::uint32_t samples_per_chunk = 0;
};

struct Track {
    std::uint32_t id = 0;
    std::uint32_t handler = 0;
    std::uint32_t timescale = 0;
    std::uint64_t media_duration = 0;
    std::string language;
    std::uint32_t format = 0;
    CodecParameters par;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> stts;
    std::vector<std::pair<std::uint32_t, std::int32_t>> ctts;
    std::vector<std::uint32_t> stss;
    bool has_stss = false;
    std::vector<SampleToChunk> stsc;
    std::vector<std::uint32_t> sizes;
    std::uint32_t constant_size = 0;
    std::uint32_t sample_count = 0;
    std::vector<std::int64_t> chunk_offsets;
    std::int64_t edit_shift = 0;
    std::int64_t empty_edit = 0;
    std::vector<Sample> samples;
    std::size_t current = 0;
    int stream_index = -1;
};

class MovDemuxer final : public DemuxerImpl {
public:
    int read_header(FormatContext &s) override {
        IOContext &pb = *s.pb;
        const std::int64_t file_size = pb.size();
        std::int64_t pos = 0;
        bool found_moov = false;
        while (pos + 8 <= file_size) {
            pb.seek(pos, SEEK_SET);
            std::int64_t size = pb.rb32();
            const std::uint32_t type = pb.rb32();
            std::int64_t header = 8;
            if (size == 1) {
                size = static_cast<std::int64_t>(pb.rb64());
                header = 16;
            } else if (size == 0) {
                size = file_size - pos;
            }
            if (size < header || pb.feof()) {
                break;
            }
            if (type == BE('m', 'o', 'o', 'v')) {
                const int ret = parse_moov(pb, pos + header, pos + size);
                if (ret < 0) {
                    return ret;
                }
                found_moov = true;
            }
            pos += size;
        }
        if (!found_moov) {
            return ERROR_INVALIDDATA;
        }
        for (auto &t : tracks_) {
            build_index(t);
            if (t.samples.empty() || t.par.codec_type == MediaType::UNKNOWN) {
                continue;
            }
            Stream *st = s.new_stream();
            t.stream_index = st->index;
            st->id = static_cast<int>(t.id);
            st->codecpar = t.par;
            st->time_base = {1, static_cast<int>(t.timescale)};
            st->start_time = t.samples.front().pts;
            st->duration = static_cast<std::int64_t>(t.media_duration);
            st->nb_frames = static_cast<std::int64_t>(t.samples.size());
            if (!t.language.empty() && t.language != "und") {
                st->metadata.set("language", t.language);
            }
            if (t.par.codec_type == MediaType::VIDEO && t.media_duration > 0) {
                st->avg_frame_rate = {static_cast<int>(static_cast<double>(t.samples.size()) * t.timescale /
                                                       static_cast<double>(t.media_duration) * 1000.0 + 0.5),
                                      1000};
                st->codecpar.framerate = st->avg_frame_rate;
            }
            st->disposition = DISPOSITION_DEFAULT;
            by_stream_.push_back(&t);
        }
        if (s.streams.empty()) {
            return ERROR_INVALIDDATA;
        }
        if (movie_timescale_ > 0 && movie_duration_ > 0) {
            s.duration = rescale(static_cast<std::int64_t>(movie_duration_), TIME_BASE, movie_timescale_);
        } else {
            s.find_stream_info();
        }
        return 0;
    }

    int read_packet(FormatContext &s, Packet &pkt) override {
        Track *best = nullptr;
        double best_time = std::numeric_limits<double>::max();
        for (Track *t : by_stream_) {
            if (t->current >= t->samples.size()) {
                continue;
            }
            const double time = static_cast<double>(t->samples[t->current].dts) / t->timescale;
            if (time < best_time) {
                best_time = time;
                best = t;
            }
        }
        if (best == nullptr) {
            return ERROR_EOF;
        }
        const Sample &sample = best->samples[best->current++];
        IOContext &pb = *s.pb;
        if (pb.seek(sample.offset, SEEK_SET) < 0) {
            return ERROR_EOF;
        }
        pkt.data.resize(sample.size);
        if (pb.read_exact(pkt.data.data(), static_cast<int>(sample.size)) != static_cast<int>(sample.size)) {
            return ERROR_EOF;
        }
        pkt.stream_index = best->stream_index;
        pkt.dts = sample.dts;
        pkt.pts = sample.pts;
        pkt.pos = sample.offset;
        pkt.flags = sample.keyframe ? PKT_FLAG_KEY : 0;
        if (best->current < best->samples.size()) {
            pkt.duration = best->samples[best->current].dts - sample.dts;
        }
        return 0;
    }

    int read_seek(FormatContext &, int stream_index, std::int64_t timestamp, int flags) override {
        if (stream_index < 0) {
            for (Track *t : by_stream_) {
                if (t->par.codec_type == MediaType::VIDEO) {
                    stream_index = t->stream_index;
                    break;
                }
            }
            if (stream_index < 0) {
                stream_index = 0;
            }
            timestamp = rescale(timestamp, by_stream_[static_cast<std::size_t>(stream_index)]->timescale, TIME_BASE);
        }
        if (stream_index >= static_cast<int>(by_stream_.size())) {
            return ERROR_EINVAL;
        }
        Track &ref = *by_stream_[static_cast<std::size_t>(stream_index)];
        std::size_t target = ref.samples.size();
        for (std::size_t i = 0; i < ref.samples.size(); ++i) {
            const bool usable = (flags & SEEK_FLAG_ANY) || ref.samples[i].keyframe;
            if (!usable) {
                continue;
            }
            if (ref.samples[i].pts <= timestamp || target == ref.samples.size()) {
                target = i;
            } else {
                break;
            }
        }
        if (target == ref.samples.size()) {
            target = 0;
        }
        ref.current = target;
        const double seconds = ref.samples.empty() ? 0.0 : static_cast<double>(ref.samples[target].dts) / ref.timescale;
        for (Track *t : by_stream_) {
            if (t == &ref) {
                continue;
            }
            std::size_t i = 0;
            while (i < t->samples.size() && static_cast<double>(t->samples[i].dts) / t->timescale < seconds) {
                ++i;
            }
            t->current = i;
        }
        return 0;
    }

private:
    struct Box {
        std::uint32_t type;
        std::int64_t start;
        std::int64_t end;
    };

    template <typename Visit>
    void children(IOContext &pb, std::int64_t start, std::int64_t end, Visit &&visit) {
        std::int64_t pos = start;
        while (pos + 8 <= end) {
            pb.seek(pos, SEEK_SET);
            std::int64_t size = pb.rb32();
            const std::uint32_t type = pb.rb32();
            std::int64_t header = 8;
            if (size == 1) {
                size = static_cast<std::int64_t>(pb.rb64());
                header = 16;
            } else if (size == 0) {
                size = end - pos;
            }
            if (size < header || pos + size > end || pb.feof()) {
                break;
            }
            visit(Box{type, pos + header, pos + size});
            pos += size;
        }
    }

    int parse_moov(IOContext &pb, std::int64_t start, std::int64_t end) {
        children(pb, start, end, [&](const Box &box) {
            if (box.type == BE('m', 'v', 'h', 'd')) {
                pb.seek(box.start, SEEK_SET);
                const unsigned version = pb.r8();
                pb.skip(3);
                if (version == 1) {
                    pb.skip(16);
                    movie_timescale_ = pb.rb32();
                    movie_duration_ = pb.rb64();
                } else {
                    pb.skip(8);
                    movie_timescale_ = pb.rb32();
                    movie_duration_ = pb.rb32();
                }
            } else if (box.type == BE('t', 'r', 'a', 'k')) {
                Track track;
                parse_trak(pb, box, track);
                if (track.timescale > 0) {
                    tracks_.push_back(std::move(track));
                }
            }
        });
        return 0;
    }

    void parse_trak(IOContext &pb, const Box &trak, Track &t) {
        children(pb, trak.start, trak.end, [&](const Box &box) {
            switch (box.type) {
            case BE('t', 'k', 'h', 'd'): {
                pb.seek(box.start, SEEK_SET);
                const unsigned version = pb.r8();
                pb.skip(3);
                pb.skip(version == 1 ? 16 : 8);
                t.id = pb.rb32();
                break;
            }
            case BE('e', 'd', 't', 's'):
                children(pb, box.start, box.end, [&](const Box &e) {
                    if (e.type == BE('e', 'l', 's', 't')) {
                        parse_elst(pb, e, t);
                    }
                });
                break;
            case BE('m', 'd', 'i', 'a'):
                parse_mdia(pb, box, t);
                break;
            default:
                break;
            }
        });
    }

    void parse_elst(IOContext &pb, const Box &box, Track &t) {
        pb.seek(box.start, SEEK_SET);
        const unsigned version = pb.r8();
        pb.skip(3);
        const std::uint32_t count = pb.rb32();
        bool media_found = false;
        for (std::uint32_t i = 0; i < count && pb.tell() < box.end; ++i) {
            std::int64_t segment = 0;
            std::int64_t media_time = 0;
            if (version == 1) {
                segment = static_cast<std::int64_t>(pb.rb64());
                media_time = static_cast<std::int64_t>(pb.rb64());
            } else {
                segment = pb.rb32();
                media_time = static_cast<std::int32_t>(pb.rb32());
            }
            pb.skip(4);
            if (media_time == -1) {
                if (!media_found) {
                    t.empty_edit += segment;
                }
            } else if (!media_found) {
                t.edit_shift = media_time;
                media_found = true;
            }
        }
    }

    void parse_mdia(IOContext &pb, const Box &mdia, Track &t) {
        children(pb, mdia.start, mdia.end, [&](const Box &box) {
            if (box.type == BE('m', 'd', 'h', 'd')) {
                pb.seek(box.start, SEEK_SET);
                const unsigned version = pb.r8();
                pb.skip(3);
                if (version == 1) {
                    pb.skip(16);
                    t.timescale = pb.rb32();
                    t.media_duration = pb.rb64();
                } else {
                    pb.skip(8);
                    t.timescale = pb.rb32();
                    t.media_duration = pb.rb32();
                }
                const unsigned lang = pb.rb16();
                if (lang != 0 && lang != 0x7fff) {
                    t.language = {static_cast<char>(((lang >> 10) & 31) + 0x60), static_cast<char>(((lang >> 5) & 31) + 0x60),
                                  static_cast<char>((lang & 31) + 0x60)};
                }
            } else if (box.type == BE('h', 'd', 'l', 'r')) {
                pb.seek(box.start + 8, SEEK_SET);
                t.handler = pb.rb32();
            } else if (box.type == BE('m', 'i', 'n', 'f')) {
                children(pb, box.start, box.end, [&](const Box &m) {
                    if (m.type == BE('s', 't', 'b', 'l')) {
                        parse_stbl(pb, m, t);
                    }
                });
            }
        });
    }

    void parse_stbl(IOContext &pb, const Box &stbl, Track &t) {
        children(pb, stbl.start, stbl.end, [&](const Box &box) {
            pb.seek(box.start, SEEK_SET);
            switch (box.type) {
            case BE('s', 't', 's', 'd'):
                parse_stsd(pb, box, t);
                break;
            case BE('s', 't', 't', 's'): {
                pb.skip(4);
                const std::uint32_t n = pb.rb32();
                for (std::uint32_t i = 0; i < n && pb.tell() + 8 <= box.end; ++i) {
                    const std::uint32_t count = pb.rb32();
                    const std::uint32_t delta = pb.rb32();
                    t.stts.emplace_back(count, delta);
                }
                break;
            }
            case BE('c', 't', 't', 's'): {
                pb.skip(4);
                const std::uint32_t n = pb.rb32();
                for (std::uint32_t i = 0; i < n && pb.tell() + 8 <= box.end; ++i) {
                    const std::uint32_t count = pb.rb32();
                    const auto offset = static_cast<std::int32_t>(pb.rb32());
                    t.ctts.emplace_back(count, offset);
                }
                break;
            }
            case BE('s', 't', 's', 's'): {
                pb.skip(4);
                const std::uint32_t n = pb.rb32();
                t.has_stss = true;
                for (std::uint32_t i = 0; i < n && pb.tell() + 4 <= box.end; ++i) {
                    t.stss.push_back(pb.rb32());
                }
                break;
            }
            case BE('s', 't', 's', 'c'): {
                pb.skip(4);
                const std::uint32_t n = pb.rb32();
                for (std::uint32_t i = 0; i < n && pb.tell() + 12 <= box.end; ++i) {
                    SampleToChunk e;
                    e.first_chunk = pb.rb32();
                    e.samples_per_chunk = pb.rb32();
                    pb.rb32();
                    t.stsc.push_back(e);
                }
                break;
            }
            case BE('s', 't', 's', 'z'): {
                pb.skip(4);
                t.constant_size = pb.rb32();
                t.sample_count = pb.rb32();
                if (t.constant_size == 0) {
                    t.sizes.reserve(t.sample_count);
                    for (std::uint32_t i = 0; i < t.sample_count && pb.tell() + 4 <= box.end; ++i) {
                        t.sizes.push_back(pb.rb32());
                    }
                    t.sample_count = static_cast<std::uint32_t>(t.sizes.size());
                }
                break;
            }
            case BE('s', 't', 'z', '2'): {
                pb.skip(4);
                pb.skip(3);
                const unsigned field = pb.r8();
                t.sample_count = pb.rb32();
                for (std::uint32_t i = 0; i < t.sample_count && pb.tell() < box.end; ++i) {
                    if (field == 4) {
                        const unsigned b = pb.r8();
                        t.sizes.push_back(b >> 4);
                        if (++i < t.sample_count) {
                            t.sizes.push_back(b & 15);
                        }
                    } else if (field == 8) {
                        t.sizes.push_back(pb.r8());
                    } else {
                        t.sizes.push_back(pb.rb16());
                    }
                }
                t.sample_count = static_cast<std::uint32_t>(t.sizes.size());
                break;
            }
            case BE('s', 't', 'c', 'o'):
            case BE('c', 'o', '6', '4'): {
                pb.skip(4);
                const std::uint32_t n = pb.rb32();
                const bool wide = box.type == BE('c', 'o', '6', '4');
                for (std::uint32_t i = 0; i < n && pb.tell() + (wide ? 8 : 4) <= box.end; ++i) {
                    t.chunk_offsets.push_back(wide ? static_cast<std::int64_t>(pb.rb64()) : static_cast<std::int64_t>(pb.rb32()));
                }
                break;
            }
            default:
                break;
            }
        });
    }

    static std::uint32_t descriptor_length(IOContext &pb) {
        std::uint32_t length = 0;
        for (int i = 0; i < 4; ++i) {
            const unsigned c = pb.r8();
            length = (length << 7) | (c & 0x7f);
            if (!(c & 0x80)) {
                break;
            }
        }
        return length;
    }

    void parse_esds(IOContext &pb, const Box &box, Track &t) {
        pb.seek(box.start + 4, SEEK_SET);
        while (pb.tell() < box.end && !pb.feof()) {
            const unsigned tag = pb.r8();
            const std::uint32_t length = descriptor_length(pb);
            const std::int64_t body = pb.tell();
            if (tag == 0x03) {
                pb.skip(2);
                const unsigned flags = pb.r8();
                if (flags & 0x80) {
                    pb.skip(2);
                }
                if (flags & 0x40) {
                    pb.skip(pb.r8());
                }
                if (flags & 0x20) {
                    pb.skip(2);
                }
                continue;
            }
            if (tag == 0x04) {
                const unsigned oti = pb.r8();
                switch (oti) {
                case 0x40:
                case 0x66:
                case 0x67:
                case 0x68:
                    t.par.codec_id = CodecID::AAC;
                    break;
                case 0x69:
                case 0x6b:
                    t.par.codec_id = CodecID::MP3;
                    break;
                case 0x20:
                    t.par.codec_id = CodecID::MPEG4;
                    break;
                case 0x21:
                    t.par.codec_id = CodecID::H264;
                    break;
                case 0x60:
                case 0x61:
                case 0x62:
                case 0x63:
                case 0x64:
                case 0x65:
                    t.par.codec_id = CodecID::MPEG2VIDEO;
                    break;
                case 0x6a:
                    t.par.codec_id = CodecID::MPEG1VIDEO;
                    break;
                case 0xa5:
                    t.par.codec_id = CodecID::AC3;
                    break;
                case 0xa9:
                    t.par.codec_id = CodecID::DTS;
                    break;
                case 0xad:
                    t.par.codec_id = CodecID::OPUS;
                    break;
                default:
                    break;
                }
                pb.skip(4);
                pb.skip(4);
                t.par.bit_rate = pb.rb32();
                continue;
            }
            if (tag == 0x05) {
                t.par.extradata.resize(length);
                t.par.extradata.resize(static_cast<std::size_t>(pb.read_exact(t.par.extradata.data(), static_cast<int>(length))));
                return;
            }
            pb.seek(body + length, SEEK_SET);
        }
    }

    void parse_stsd(IOContext &pb, const Box &box, Track &t) {
        pb.skip(4);
        const std::uint32_t entries = pb.rb32();
        if (entries == 0) {
            return;
        }
        const std::int64_t entry_start = pb.tell();
        const std::int64_t entry_size = pb.rb32();
        const std::uint32_t format = pb.rb32();
        const std::int64_t entry_end = std::min(box.end, entry_start + entry_size);
        t.format = format;
        pb.skip(6);
        pb.skip(2);
        auto &par = t.par;
        par.codec_tag = format;
        const bool video = t.handler == BE('v', 'i', 'd', 'e');
        const bool audio = t.handler == BE('s', 'o', 'u', 'n');
        const bool text = t.handler == BE('s', 'b', 't', 'l') || t.handler == BE('t', 'e', 'x', 't') ||
                          t.handler == BE('s', 'u', 'b', 't') || t.handler == BE('c', 'l', 'c', 'p');
        std::int64_t children_start = entry_end;
        if (video) {
            par.codec_type = MediaType::VIDEO;
            pb.skip(16);
            par.width = static_cast<int>(pb.rb16());
            par.height = static_cast<int>(pb.rb16());
            pb.skip(14);
            pb.skip(32);
            par.bits_per_coded_sample = static_cast<int>(pb.rb16());
            pb.skip(2);
            children_start = pb.tell();
            switch (format) {
            case BE('a', 'v', 'c', '1'):
            case BE('a', 'v', 'c', '3'):
                par.codec_id = CodecID::H264;
                break;
            case BE('h', 'v', 'c', '1'):
            case BE('h', 'e', 'v', '1'):
                par.codec_id = CodecID::HEVC;
                break;
            case BE('m', 'p', '4', 'v'):
                par.codec_id = CodecID::MPEG4;
                break;
            case BE('a', 'v', '0', '1'):
                par.codec_id = CodecID::AV1;
                break;
            case BE('v', 'p', '0', '9'):
                par.codec_id = CodecID::VP9;
                break;
            case BE('v', 'p', '0', '8'):
                par.codec_id = CodecID::VP8;
                break;
            case BE('j', 'p', 'e', 'g'):
                par.codec_id = CodecID::MJPEG;
                break;
            case BE('a', 'p', 'c', 'n'):
            case BE('a', 'p', 'c', 'h'):
            case BE('a', 'p', 'c', 's'):
            case BE('a', 'p', 'c', 'o'):
                par.codec_id = CodecID::PRORES;
                break;
            default:
                break;
            }
        } else if (audio) {
            par.codec_type = MediaType::AUDIO;
            const unsigned version = pb.rb16();
            pb.skip(6);
            int channels = static_cast<int>(pb.rb16());
            par.bits_per_coded_sample = static_cast<int>(pb.rb16());
            pb.skip(4);
            par.sample_rate = static_cast<int>(pb.rb32() >> 16);
            if (version == 1) {
                pb.skip(16);
            } else if (version == 2) {
                pb.skip(4);
                std::uint64_t bits = pb.rb64();
                double rate = 0.0;
                std::memcpy(&rate, &bits, sizeof rate);
                par.sample_rate = static_cast<int>(rate);
                channels = static_cast<int>(pb.rb32());
                pb.skip(20);
            }
            par.ch_layout = channel_layout_default(channels);
            children_start = pb.tell();
            switch (format) {
            case BE('m', 'p', '4', 'a'):
                par.codec_id = CodecID::AAC;
                break;
            case BE('a', 'c', '-', '3'):
                par.codec_id = CodecID::AC3;
                break;
            case BE('e', 'c', '-', '3'):
                par.codec_id = CodecID::EAC3;
                break;
            case BE('O', 'p', 'u', 's'):
                par.codec_id = CodecID::OPUS;
                break;
            case BE('f', 'L', 'a', 'C'):
                par.codec_id = CodecID::FLAC;
                break;
            case BE('a', 'l', 'a', 'c'):
                par.codec_id = CodecID::ALAC;
                break;
            case BE('.', 'm', 'p', '3'):
                par.codec_id = CodecID::MP3;
                break;
            case BE('s', 'o', 'w', 't'):
                par.codec_id = par.bits_per_coded_sample == 8 ? CodecID::PCM_S8 : CodecID::PCM_S16LE;
                break;
            case BE('t', 'w', 'o', 's'):
                par.codec_id = par.bits_per_coded_sample == 8 ? CodecID::PCM_S8 : CodecID::PCM_S16BE;
                break;
            case BE('l', 'p', 'c', 'm'):
                par.codec_id = CodecID::PCM_S16LE;
                break;
            default:
                break;
            }
        } else if (text) {
            par.codec_type = MediaType::SUBTITLE;
            switch (format) {
            case BE('t', 'x', '3', 'g'):
            case BE('t', 'e', 'x', 't'):
                par.codec_id = CodecID::MOV_TEXT;
                break;
            case BE('w', 'v', 't', 't'):
                par.codec_id = CodecID::WEBVTT;
                break;
            default:
                break;
            }
            children_start = entry_end;
        } else {
            return;
        }
        children(pb, children_start, entry_end, [&](const Box &c) {
            if (c.type == BE('a', 'v', 'c', 'C') || c.type == BE('h', 'v', 'c', 'C') || c.type == BE('a', 'v', '1', 'C') ||
                c.type == BE('v', 'p', 'c', 'C') || c.type == BE('d', 'O', 'p', 's') || c.type == BE('d', 'f', 'L', 'a')) {
                par.extradata.resize(static_cast<std::size_t>(c.end - c.start));
                pb.seek(c.start, SEEK_SET);
                par.extradata.resize(static_cast<std::size_t>(pb.read_exact(par.extradata.data(), static_cast<int>(c.end - c.start))));
            } else if (c.type == BE('e', 's', 'd', 's')) {
                parse_esds(pb, c, t);
            } else if (c.type == BE('w', 'a', 'v', 'e')) {
                children(pb, c.start, c.end, [&](const Box &w) {
                    if (w.type == BE('e', 's', 'd', 's')) {
                        parse_esds(pb, w, t);
                    }
                });
            } else if (c.type == BE('p', 'a', 's', 'p')) {
                pb.seek(c.start, SEEK_SET);
                par.sample_aspect_ratio.num = static_cast<int>(pb.rb32());
                par.sample_aspect_ratio.den = static_cast<int>(pb.rb32());
            }
        });
    }

    void build_index(Track &t) {
        const std::uint32_t count = t.constant_size ? t.sample_count : static_cast<std::uint32_t>(t.sizes.size());
        if (count == 0 || t.chunk_offsets.empty() || t.stsc.empty()) {
            return;
        }
        t.samples.resize(count);
        std::size_t sample = 0;
        for (std::size_t e = 0; e < t.stsc.size() && sample < count; ++e) {
            const std::uint32_t first = t.stsc[e].first_chunk;
            const std::uint32_t last = e + 1 < t.stsc.size() ? t.stsc[e + 1].first_chunk : static_cast<std::uint32_t>(t.chunk_offsets.size() + 1);
            for (std::uint32_t chunk = first; chunk < last && sample < count; ++chunk) {
                if (chunk == 0 || chunk > t.chunk_offsets.size()) {
                    break;
                }
                std::int64_t offset = t.chunk_offsets[chunk - 1];
                for (std::uint32_t k = 0; k < t.stsc[e].samples_per_chunk && sample < count; ++k, ++sample) {
                    const std::uint32_t size = t.constant_size ? t.constant_size : t.sizes[sample];
                    t.samples[sample].offset = offset;
                    t.samples[sample].size = size;
                    offset += size;
                }
            }
        }
        t.samples.resize(sample);
        std::int64_t dts = 0;
        std::size_t index = 0;
        for (const auto &[n, delta] : t.stts) {
            for (std::uint32_t k = 0; k < n && index < t.samples.size(); ++k, ++index) {
                t.samples[index].dts = dts;
                dts += delta;
            }
        }
        for (; index < t.samples.size(); ++index) {
            t.samples[index].dts = dts;
        }
        index = 0;
        for (const auto &[n, offset] : t.ctts) {
            for (std::uint32_t k = 0; k < n && index < t.samples.size(); ++k, ++index) {
                t.samples[index].pts = t.samples[index].dts + offset;
            }
        }
        for (; index < t.samples.size(); ++index) {
            t.samples[index].pts = t.samples[index].dts;
        }
        if (t.has_stss) {
            for (std::uint32_t k : t.stss) {
                if (k >= 1 && k <= t.samples.size()) {
                    t.samples[k - 1].keyframe = true;
                }
            }
        } else {
            for (auto &s : t.samples) {
                s.keyframe = true;
            }
        }
        const std::int64_t delay = movie_timescale_ > 0 ? rescale(t.empty_edit, t.timescale, movie_timescale_) : 0;
        const std::int64_t shift = delay - t.edit_shift;
        if (shift != 0) {
            for (auto &s : t.samples) {
                s.dts += shift;
                s.pts += shift;
            }
        }
    }

    std::uint32_t movie_timescale_ = 0;
    std::uint64_t movie_duration_ = 0;
    std::vector<Track> tracks_;
    std::vector<Track *> by_stream_;
};

int mov_probe(const ProbeData &p) {
    if (p.buf.size() < 12) {
        return 0;
    }
    const std::uint32_t type = static_cast<std::uint32_t>(p.buf[4]) << 24 | static_cast<std::uint32_t>(p.buf[5]) << 16 |
                               static_cast<std::uint32_t>(p.buf[6]) << 8 | p.buf[7];
    switch (type) {
    case BE('f', 't', 'y', 'p'):
    case BE('m', 'o', 'o', 'v'):
    case BE('m', 'd', 'a', 't'):
    case BE('w', 'i', 'd', 'e'):
    case BE('f', 'r', 'e', 'e'):
    case BE('s', 'k', 'i', 'p'):
    case BE('p', 'n', 'o', 't'):
        return PROBE_SCORE_MAX;
    default:
        return 0;
    }
}

const InputFormatRegistrar registrar{InputFormat{
    "mov,mp4,m4a,3gp,3g2,mj2", "QuickTime / MOV", "mov,mp4,m4a,3gp,3g2,mj2,psp,m4v,m4b,ism,ismv,isma,f4v,avif,heic,heif",
    "video/mp4", 0, mov_probe, [] { return std::make_unique<MovDemuxer>(); }}};

}

}
