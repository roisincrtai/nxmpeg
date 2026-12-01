#include "libnxformat/demux.hpp"

#include <cstring>

namespace nx {

namespace {

class MidDemuxer final : public DemuxerImpl {
public:
    int read_header(FormatContext &s) override {
        IOContext &pb = *s.pb;
        const std::int64_t size = pb.size();
        if (size < 14 || size > (64 << 20)) {
            return ERROR_INVALIDDATA;
        }
        file_.resize(static_cast<std::size_t>(size));
        pb.seek(0, SEEK_SET);
        if (pb.read_exact(file_.data(), static_cast<int>(size)) != size || std::memcmp(file_.data(), "MThd", 4) != 0) {
            return ERROR_INVALIDDATA;
        }
        Stream *st = s.new_stream();
        st->codecpar.codec_type = MediaType::AUDIO;
        st->codecpar.codec_id = CodecID::MIDI;
        st->codecpar.sample_rate = 44100;
        st->codecpar.ch_layout = channel_layout_default(2);
        st->time_base = {1, 1000};
        st->start_time = 0;
        return 0;
    }

    int read_packet(FormatContext &, Packet &pkt) override {
        if (sent_) {
            return ERROR_EOF;
        }
        sent_ = true;
        pkt.stream_index = 0;
        pkt.pts = pkt.dts = 0;
        pkt.flags |= PKT_FLAG_KEY;
        pkt.data = file_;
        return 0;
    }

    int read_seek(FormatContext &, int, std::int64_t timestamp, int) override {
        if (timestamp != 0) {
            return ERROR_PATCHWELCOME;
        }
        sent_ = false;
        return 0;
    }

private:
    std::vector<std::uint8_t> file_;
    bool sent_ = false;
};

int mid_probe(const ProbeData &p) {
    return (p.buf.size() >= 14 && std::memcmp(p.buf.data(), "MThd", 4) == 0) ? PROBE_SCORE_MAX : 0;
}

const InputFormatRegistrar registrar{InputFormat{
    "mid", "Standard MIDI File", "mid,midi,smf", "audio/midi", 0, mid_probe,
    [] { return std::make_unique<MidDemuxer>(); }}};

}

}
