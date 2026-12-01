#include "libnxformat/demux.hpp"

#include <algorithm>
#include <cctype>
#include <optional>
#include <string>

namespace nx {

namespace {

struct Cue {
    std::int64_t startMs = 0;
    std::int64_t endMs = 0;
    std::string text;
};

std::optional<std::int64_t> parseTime(const std::string &s, std::size_t &at) {
    int parts[4] = {0, 0, 0, 0};
    int index = 0;
    int digits = 0;
    while (at < s.size() && index < 4) {
        const char c = s[at];
        if (std::isdigit(static_cast<unsigned char>(c))) {
            parts[index] = parts[index] * 10 + (c - '0');
            ++digits;
            ++at;
        } else if ((c == ':' && index < 2) || ((c == ',' || c == '.') && index == 2)) {
            ++index;
            ++at;
        } else {
            break;
        }
    }
    if (index != 3 || digits == 0) {
        return std::nullopt;
    }
    return ((static_cast<std::int64_t>(parts[0]) * 60 + parts[1]) * 60 + parts[2]) * 1000 + parts[3];
}

bool parseTiming(const std::string &line, Cue &cue) {
    std::size_t at = 0;
    while (at < line.size() && std::isspace(static_cast<unsigned char>(line[at]))) {
        ++at;
    }
    const auto start = parseTime(line, at);
    const auto arrow = line.find("-->", at);
    if (!start || arrow == std::string::npos) {
        return false;
    }
    at = arrow + 3;
    while (at < line.size() && std::isspace(static_cast<unsigned char>(line[at]))) {
        ++at;
    }
    const auto end = parseTime(line, at);
    if (!end) {
        return false;
    }
    cue.startMs = *start;
    cue.endMs = *end;
    return true;
}

class SrtDemuxer final : public DemuxerImpl {
public:
    int read_header(FormatContext &s) override {
        IOContext &pb = *s.pb;
        const std::int64_t total = pb.size();
        if (total <= 0 || total > (32 << 20)) {
            return ERROR_INVALIDDATA;
        }
        std::string text(static_cast<std::size_t>(total), '\0');
        pb.seek(0, SEEK_SET);
        text.resize(static_cast<std::size_t>(pb.read_exact(reinterpret_cast<std::uint8_t *>(text.data()), static_cast<int>(total))));
        if (text.rfind("\xEF\xBB\xBF", 0) == 0) {
            text.erase(0, 3);
        }
        std::vector<std::string> lines;
        std::size_t begin = 0;
        while (begin <= text.size()) {
            std::size_t end = text.find('\n', begin);
            if (end == std::string::npos) {
                end = text.size();
            }
            std::string line = text.substr(begin, end - begin);
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            lines.push_back(std::move(line));
            begin = end + 1;
        }
        for (std::size_t i = 0; i < lines.size(); ++i) {
            Cue cue;
            if (!parseTiming(lines[i], cue)) {
                continue;
            }
            std::size_t j = i + 1;
            while (j < lines.size() && !lines[j].empty()) {
                if (!cue.text.empty()) {
                    cue.text += '\n';
                }
                cue.text += lines[j];
                ++j;
            }
            cues_.push_back(std::move(cue));
            i = j;
        }
        if (cues_.empty()) {
            return ERROR_INVALIDDATA;
        }
        std::stable_sort(cues_.begin(), cues_.end(), [](const Cue &a, const Cue &b) { return a.startMs < b.startMs; });
        Stream *st = s.new_stream();
        st->codecpar.codec_type = MediaType::SUBTITLE;
        st->codecpar.codec_id = CodecID::SUBRIP;
        st->time_base = {1, 1000};
        st->start_time = 0;
        st->duration = cues_.back().endMs;
        return 0;
    }

    int read_packet(FormatContext &, Packet &pkt) override {
        if (next_ >= cues_.size()) {
            return ERROR_EOF;
        }
        const Cue &cue = cues_[next_++];
        pkt.stream_index = 0;
        pkt.pts = pkt.dts = cue.startMs;
        pkt.duration = cue.endMs - cue.startMs;
        pkt.flags |= PKT_FLAG_KEY;
        pkt.data.assign(cue.text.begin(), cue.text.end());
        return 0;
    }

    int read_seek(FormatContext &, int, std::int64_t timestamp, int) override {
        next_ = 0;
        while (next_ < cues_.size() && cues_[next_].endMs < timestamp) {
            ++next_;
        }
        return 0;
    }

private:
    std::vector<Cue> cues_;
    std::size_t next_ = 0;
};

int srt_probe(const ProbeData &data) {
    std::string head(data.buf.begin(), data.buf.end());
    if (head.rfind("\xEF\xBB\xBF", 0) == 0) {
        head.erase(0, 3);
    }
    std::size_t at = 0;
    while (at < head.size() && std::isspace(static_cast<unsigned char>(head[at]))) {
        ++at;
    }
    while (at < head.size() && std::isdigit(static_cast<unsigned char>(head[at]))) {
        ++at;
    }
    const auto newline = head.find('\n', at);
    if (newline == std::string::npos) {
        return 0;
    }
    const auto lineEnd = head.find('\n', newline + 1);
    Cue cue;
    if (parseTiming(head.substr(newline + 1, lineEnd == std::string::npos ? std::string::npos : lineEnd - newline - 1), cue)) {
        return 80;
    }
    return 0;
}

const InputFormatRegistrar registrar{InputFormat{
    "srt", "SubRip subtitle", "srt", "application/x-subrip", 0, srt_probe,
    [] { return std::make_unique<SrtDemuxer>(); }}};

}

}
