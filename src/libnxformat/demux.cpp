#include "libnxformat/demux.hpp"
#include "libnxcodec/codec_desc.hpp"
#include "libnxcodec/codec.hpp"
#include "libnxutil/channel_layout.hpp"

#include <algorithm>
#include <cstdio>

namespace nx {

FormatContext::FormatContext() = default;
FormatContext::~FormatContext() = default;

int FormatContext::open_input(std::unique_ptr<FormatContext> &out, const std::string &url, const InputFormat *fmt) {
    auto pb = IOContext::open(url);
    if (!pb) {
        return ERROR_IO;
    }
    return open_input(out, std::move(pb), fmt);
}

int FormatContext::open_input(std::unique_ptr<FormatContext> &out, std::unique_ptr<IOContext> pb, const InputFormat *fmt) {
    out.reset();
    if (!pb) {
        return ERROR_EINVAL;
    }
    std::unique_ptr<FormatContext> s(new FormatContext());
    s->url = pb->url();
    if (fmt == nullptr) {
        ProbeData probe;
        probe.filename = s->url;
        int score = 0;
        for (int size = PROBE_BUF_MIN; size <= PROBE_BUF_MAX; size <<= 2) {
            probe.buf = pb->peek(size);
            fmt = probe_input_format(probe, score);
            if (score > PROBE_SCORE_RETRY || static_cast<int>(probe.buf.size()) < size) {
                break;
            }
        }
        if (fmt == nullptr) {
            return ERROR_DEMUXER_NOT_FOUND;
        }
    }
    if (!fmt->create) {
        return ERROR_DEMUXER_NOT_FOUND;
    }
    s->iformat = fmt;
    s->pb = std::move(pb);
    s->priv_ = fmt->create();
    const int ret = s->priv_->read_header(*s);
    if (ret < 0) {
        return ret;
    }
    for (std::size_t i = 0; i < s->streams.size(); ++i) {
        s->streams[i]->index = static_cast<int>(i);
    }
    out = std::move(s);
    return 0;
}

int FormatContext::find_stream_info() {
    std::int64_t longest = NOPTS_VALUE;
    for (const auto &st : streams) {
        if (st->duration != NOPTS_VALUE && st->time_base.den != 0) {
            longest = std::max(longest, rescale_q(st->duration, st->time_base, TIME_BASE_Q));
        }
    }
    if (duration == NOPTS_VALUE) {
        duration = longest;
    }
    return 0;
}

int FormatContext::read_frame(Packet &packet) {
    packet.unref();
    const int ret = priv_->read_packet(*this, packet);
    if (ret >= 0 && packet.stream_index >= 0 && packet.stream_index < static_cast<int>(streams.size())) {
        packet.time_base = streams[static_cast<std::size_t>(packet.stream_index)]->time_base;
    }
    return ret;
}

int FormatContext::seek_frame(int stream_index, std::int64_t timestamp, int flags) {
    return priv_->read_seek(*this, stream_index, timestamp, flags);
}

int FormatContext::find_best_stream(MediaType type, int wanted_stream, int) const {
    if (wanted_stream >= 0) {
        if (wanted_stream < static_cast<int>(streams.size()) &&
            streams[static_cast<std::size_t>(wanted_stream)]->codecpar.codec_type == type) {
            return wanted_stream;
        }
        return ERROR_STREAM_NOT_FOUND;
    }
    int best = ERROR_STREAM_NOT_FOUND;
    int bestScore = -1;
    for (const auto &st : streams) {
        if (st->codecpar.codec_type != type) {
            continue;
        }
        int score = 0;
        if (find_decoder(st->codecpar.codec_id) != nullptr) {
            score += 4;
        }
        if (st->disposition & DISPOSITION_DEFAULT) {
            score += 2;
        }
        if (score > bestScore) {
            bestScore = score;
            best = st->index;
        }
    }
    return best;
}

Stream *FormatContext::new_stream() {
    auto st = std::make_unique<Stream>();
    st->index = static_cast<int>(streams.size());
    streams.push_back(std::move(st));
    return streams.back().get();
}

void dump_format(const FormatContext &s, std::string &out) {
    char line[256];
    std::snprintf(line, sizeof line, "Input '%s', format %s\n", s.url.c_str(), s.iformat ? s.iformat->name.c_str() : "?");
    out += line;
    if (s.duration != NOPTS_VALUE) {
        std::snprintf(line, sizeof line, "  Duration: %.3f s\n", static_cast<double>(s.duration) / TIME_BASE);
        out += line;
    }
    for (const auto &st : s.streams) {
        const auto &p = st->codecpar;
        std::snprintf(line, sizeof line, "  Stream #%d: %s: %s", st->index, std::string(get_media_type_string(p.codec_type)).c_str(),
                      std::string(codec_get_name(p.codec_id)).c_str());
        out += line;
        if (p.codec_type == MediaType::VIDEO) {
            std::snprintf(line, sizeof line, ", %dx%d", p.width, p.height);
            out += line;
        } else if (p.codec_type == MediaType::AUDIO) {
            std::snprintf(line, sizeof line, ", %d Hz, %d ch", p.sample_rate, p.ch_layout.nb_channels);
            out += line;
        }
        if (auto lang = st->metadata.get("language")) {
            out += " (" + *lang + ")";
        }
        out += "\n";
    }
}

}
