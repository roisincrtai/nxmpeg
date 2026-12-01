#include "libnxformat/demux.hpp"
#include "libnxformat/riff.hpp"

#include <algorithm>
#include <cstring>

namespace nx {

namespace {

constexpr int MAX_PACKET_SIZE = 4096;

class WavDemuxer final : public DemuxerImpl {
public:
    int read_header(FormatContext &s) override {
        IOContext &pb = *s.pb;
        if (pb.rl32() != MKTAG('R', 'I', 'F', 'F')) {
            return ERROR_INVALIDDATA;
        }
        pb.rl32();
        if (pb.rl32() != MKTAG('W', 'A', 'V', 'E')) {
            return ERROR_INVALIDDATA;
        }
        Stream *st = nullptr;
        while (!pb.feof()) {
            const std::uint32_t tag = pb.rl32();
            const std::uint32_t size = pb.rl32();
            if (pb.feof()) {
                break;
            }
            const std::int64_t start = pb.tell();
            if (tag == MKTAG('f', 'm', 't', ' ')) {
                st = s.new_stream();
                auto &par = st->codecpar;
                par.codec_type = MediaType::AUDIO;
                std::uint32_t format = pb.rl16();
                par.ch_layout = channel_layout_default(static_cast<int>(pb.rl16()));
                par.sample_rate = static_cast<int>(pb.rl32());
                par.bit_rate = static_cast<std::int64_t>(pb.rl32()) * 8;
                par.block_align = static_cast<int>(pb.rl16());
                par.bits_per_coded_sample = static_cast<int>(pb.rl16());
                if (size > 16) {
                    const int cb = static_cast<int>(pb.rl16());
                    if (format == 0xfffe && cb >= 22) {
                        pb.rl16();
                        pb.rl32();
                        format = pb.rl16();
                    }
                }
                par.codec_tag = format;
                par.codec_id = wav_codec_get_id(format, par.bits_per_coded_sample);
            } else if (tag == MKTAG('d', 'a', 't', 'a')) {
                if (st == nullptr) {
                    return ERROR_INVALIDDATA;
                }
                data_start_ = start;
                data_end_ = std::min<std::int64_t>(start + size, pb.size());
                block_align_ = std::max(1, st->codecpar.block_align);
                st->time_base = {1, std::max(1, st->codecpar.sample_rate)};
                st->start_time = 0;
                st->duration = (data_end_ - data_start_) / block_align_;
                pb.seek(data_start_, SEEK_SET);
                s.find_stream_info();
                return 0;
            }
            if (pb.seek(start + size + (size & 1), SEEK_SET) < 0) {
                break;
            }
        }
        return ERROR_INVALIDDATA;
    }

    int read_packet(FormatContext &s, Packet &pkt) override {
        IOContext &pb = *s.pb;
        const std::int64_t left = data_end_ - pb.tell();
        if (left < block_align_) {
            return ERROR_EOF;
        }
        int size = static_cast<int>(std::min<std::int64_t>(left, MAX_PACKET_SIZE));
        size -= size % block_align_;
        if (size <= 0) {
            size = block_align_;
        }
        pkt.pos = pb.tell();
        pkt.data.resize(static_cast<std::size_t>(size));
        pkt.data.resize(static_cast<std::size_t>(pb.read_exact(pkt.data.data(), size)));
        if (pkt.data.empty()) {
            return ERROR_EOF;
        }
        pkt.stream_index = 0;
        pkt.pts = pkt.dts = (pkt.pos - data_start_) / block_align_;
        pkt.duration = static_cast<std::int64_t>(pkt.data.size()) / block_align_;
        pkt.flags |= PKT_FLAG_KEY;
        return 0;
    }

    int read_seek(FormatContext &s, int, std::int64_t timestamp, int) override {
        const std::int64_t pos = data_start_ + std::max<std::int64_t>(0, timestamp) * block_align_;
        return s.pb->seek(std::min(pos, data_end_), SEEK_SET) < 0 ? ERROR_IO : 0;
    }

private:
    std::int64_t data_start_ = 0;
    std::int64_t data_end_ = 0;
    int block_align_ = 1;
};

int wav_probe(const ProbeData &p) {
    if (p.buf.size() >= 12 && std::memcmp(p.buf.data(), "RIFF", 4) == 0 && std::memcmp(p.buf.data() + 8, "WAVE", 4) == 0) {
        return PROBE_SCORE_MAX;
    }
    return 0;
}

const InputFormatRegistrar registrar{InputFormat{
    "wav", "WAV / WAVE (Waveform Audio)", "wav", "audio/x-wav", 0, wav_probe,
    [] { return std::make_unique<WavDemuxer>(); }}};

}

}
