#include "libnxformat/demux.hpp"
#include "libnxformat/riff.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace nx {

namespace {

constexpr std::uint32_t TAG_RIFF = MKTAG('R', 'I', 'F', 'F');
constexpr std::uint32_t TAG_AVI = MKTAG('A', 'V', 'I', ' ');
constexpr std::uint32_t TAG_AVIX = MKTAG('A', 'V', 'I', 'X');
constexpr std::uint32_t TAG_LIST = MKTAG('L', 'I', 'S', 'T');
constexpr std::uint32_t TAG_HDRL = MKTAG('h', 'd', 'r', 'l');
constexpr std::uint32_t TAG_STRL = MKTAG('s', 't', 'r', 'l');
constexpr std::uint32_t TAG_MOVI = MKTAG('m', 'o', 'v', 'i');
constexpr std::uint32_t TAG_STRH = MKTAG('s', 't', 'r', 'h');
constexpr std::uint32_t TAG_STRF = MKTAG('s', 't', 'r', 'f');
constexpr std::uint32_t TAG_STRN = MKTAG('s', 't', 'r', 'n');
constexpr std::uint32_t TAG_VIDS = MKTAG('v', 'i', 'd', 's');
constexpr std::uint32_t TAG_AUDS = MKTAG('a', 'u', 'd', 's');
constexpr std::uint32_t TAG_TXTS = MKTAG('t', 'x', 't', 's');

std::uint16_t get16(const std::vector<std::uint8_t> &b, std::size_t at) {
    return at + 2 <= b.size() ? static_cast<std::uint16_t>(b[at] | (b[at + 1] << 8)) : 0;
}

std::uint32_t get32(const std::vector<std::uint8_t> &b, std::size_t at) {
    return at + 4 <= b.size() ? static_cast<std::uint32_t>(b[at]) | static_cast<std::uint32_t>(b[at + 1]) << 8 |
                                    static_cast<std::uint32_t>(b[at + 2]) << 16 | static_cast<std::uint32_t>(b[at + 3]) << 24
                              : 0;
}

int stream_number(std::uint32_t tag) {
    const int a = static_cast<int>(tag & 0xff) - '0';
    const int b = static_cast<int>((tag >> 8) & 0xff) - '0';
    return (a < 0 || a > 9 || b < 0 || b > 9) ? -1 : a * 10 + b;
}

struct AviStream {
    std::int64_t frame_offset = 0;
    int sample_size = 1;
};

class AviDemuxer final : public DemuxerImpl {
public:
    int read_header(FormatContext &s) override {
        IOContext &pb = *s.pb;
        if (pb.rl32() != TAG_RIFF) {
            return ERROR_INVALIDDATA;
        }
        pb.rl32();
        if (pb.rl32() != TAG_AVI) {
            return ERROR_INVALIDDATA;
        }
        while (!pb.feof()) {
            const std::uint32_t tag = pb.rl32();
            const std::uint32_t size = pb.rl32();
            if (pb.feof()) {
                break;
            }
            const std::int64_t start = pb.tell();
            if (tag == TAG_LIST) {
                const std::uint32_t kind = pb.rl32();
                if (kind == TAG_HDRL) {
                    read_hdrl(s, start + size);
                } else if (kind == TAG_MOVI) {
                    movi_end_ = std::min<std::int64_t>(start + size, pb.size());
                    if (s.streams.empty()) {
                        return ERROR_INVALIDDATA;
                    }
                    s.find_stream_info();
                    return 0;
                }
            }
            if (pb.seek(start + size + (size & 1), SEEK_SET) < 0) {
                break;
            }
        }
        return ERROR_INVALIDDATA;
    }

    int read_packet(FormatContext &s, Packet &pkt) override {
        IOContext &pb = *s.pb;
        while (true) {
            if (pb.tell() + 8 > movi_end_ && !next_riff(pb)) {
                return ERROR_EOF;
            }
            const std::int64_t pos = pb.tell();
            const std::uint32_t tag = pb.rl32();
            const std::uint32_t size = pb.rl32();
            if (pb.feof()) {
                return ERROR_EOF;
            }
            if (tag == TAG_LIST) {
                pb.rl32();
                continue;
            }
            const std::int64_t next = pb.tell() + size + (size & 1);
            const int index = stream_number(tag);
            if (index < 0 || index >= static_cast<int>(s.streams.size())) {
                if (pb.seek(next, SEEK_SET) < 0) {
                    return ERROR_EOF;
                }
                continue;
            }
            pkt.data.resize(size);
            if (pb.read_exact(pkt.data.data(), static_cast<int>(size)) != static_cast<int>(size)) {
                return ERROR_EOF;
            }
            pb.seek(next, SEEK_SET);
            AviStream &ast = avi_streams_[static_cast<std::size_t>(index)];
            const Stream &st = *s.streams[static_cast<std::size_t>(index)];
            pkt.stream_index = index;
            pkt.pos = pos;
            pkt.pts = pkt.dts = ast.frame_offset;
            if (st.codecpar.codec_type == MediaType::AUDIO) {
                pkt.duration = static_cast<std::int64_t>(size) / std::max(1, ast.sample_size);
                pkt.flags |= PKT_FLAG_KEY;
            } else {
                pkt.duration = 1;
                if (((tag >> 16) & 0xff) == 'd' && ((tag >> 24) & 0xff) == 'b') {
                    pkt.flags |= PKT_FLAG_KEY;
                }
            }
            ast.frame_offset += pkt.duration;
            if (size == 0) {
                continue;
            }
            return 0;
        }
    }

private:
    bool next_riff(IOContext &pb) {
        if (pb.seek(movi_end_ + (movi_end_ & 1), SEEK_SET) < 0) {
            return false;
        }
        while (!pb.feof()) {
            const std::uint32_t tag = pb.rl32();
            const std::uint32_t size = pb.rl32();
            if (pb.feof()) {
                return false;
            }
            const std::int64_t start = pb.tell();
            if (tag == TAG_RIFF) {
                if (pb.rl32() == TAG_AVIX) {
                    continue;
                }
            } else if (tag == TAG_LIST && pb.rl32() == TAG_MOVI) {
                movi_end_ = std::min<std::int64_t>(start + size, pb.size());
                return true;
            }
            if (pb.seek(start + size + (size & 1), SEEK_SET) < 0) {
                return false;
            }
        }
        return false;
    }

    void read_hdrl(FormatContext &s, std::int64_t end) {
        IOContext &pb = *s.pb;
        while (pb.tell() + 8 <= end && !pb.feof()) {
            const std::uint32_t tag = pb.rl32();
            const std::uint32_t size = pb.rl32();
            const std::int64_t start = pb.tell();
            if (tag == TAG_LIST && pb.rl32() == TAG_STRL) {
                read_strl(s, start + size);
            }
            pb.seek(start + size + (size & 1), SEEK_SET);
        }
    }

    void read_strl(FormatContext &s, std::int64_t end) {
        IOContext &pb = *s.pb;
        Stream *st = s.new_stream();
        AviStream ast;
        std::uint32_t kind = 0;
        std::uint32_t handler = 0;
        while (pb.tell() + 8 <= end && !pb.feof()) {
            const std::uint32_t tag = pb.rl32();
            const std::uint32_t size = pb.rl32();
            const std::int64_t start = pb.tell();
            std::vector<std::uint8_t> body(size);
            body.resize(static_cast<std::size_t>(pb.read_exact(body.data(), static_cast<int>(size))));
            if (tag == TAG_STRH) {
                kind = get32(body, 0);
                handler = get32(body, 4);
                const std::uint32_t scale = get32(body, 20);
                const std::uint32_t rate = get32(body, 24);
                st->start_time = get32(body, 28);
                st->duration = get32(body, 32);
                st->nb_frames = st->duration;
                ast.sample_size = static_cast<int>(get32(body, 44));
                if (scale != 0 && rate != 0) {
                    st->time_base = {static_cast<int>(scale), static_cast<int>(rate)};
                }
            } else if (tag == TAG_STRF) {
                auto &par = st->codecpar;
                if (kind == TAG_VIDS) {
                    par.codec_type = MediaType::VIDEO;
                    par.width = static_cast<int>(get32(body, 4));
                    par.height = std::abs(static_cast<std::int32_t>(get32(body, 8)));
                    par.bits_per_coded_sample = get16(body, 14);
                    const std::uint32_t compression = get32(body, 16);
                    par.codec_tag = compression;
                    par.codec_id = codec_get_id(riff_video_tags(), compression);
                    if (par.codec_id == CodecID::NONE) {
                        par.codec_id = codec_get_id(riff_video_tags(), handler);
                    }
                    if (body.size() > 40) {
                        par.extradata.assign(body.begin() + 40, body.end());
                    }
                    if (st->time_base.num != 0) {
                        st->avg_frame_rate = {st->time_base.den, st->time_base.num};
                        par.framerate = st->avg_frame_rate;
                    }
                } else if (kind == TAG_AUDS) {
                    par.codec_type = MediaType::AUDIO;
                    const std::uint16_t format = get16(body, 0);
                    par.ch_layout = channel_layout_default(get16(body, 2));
                    par.sample_rate = static_cast<int>(get32(body, 4));
                    par.bit_rate = static_cast<std::int64_t>(get32(body, 8)) * 8;
                    par.block_align = get16(body, 12);
                    par.bits_per_coded_sample = get16(body, 14);
                    par.codec_tag = format;
                    par.codec_id = wav_codec_get_id(format, par.bits_per_coded_sample);
                    if (body.size() > 18) {
                        par.extradata.assign(body.begin() + 18, body.end());
                    }
                    ast.sample_size = std::max(1, par.block_align);
                } else if (kind == TAG_TXTS) {
                    par.codec_type = MediaType::SUBTITLE;
                }
            } else if (tag == TAG_STRN) {
                std::string name(body.begin(), body.end());
                name = name.c_str();
                st->metadata.set("title", name);
            }
            pb.seek(start + size + (size & 1), SEEK_SET);
        }
        if (st->codecpar.codec_type == MediaType::UNKNOWN) {
            st->codecpar.codec_type = MediaType::DATA;
        }
        avi_streams_.push_back(ast);
    }

    std::int64_t movi_end_ = 0;
    std::vector<AviStream> avi_streams_;
};

int avi_probe(const ProbeData &p) {
    if (p.buf.size() >= 12 && std::memcmp(p.buf.data(), "RIFF", 4) == 0 &&
        (std::memcmp(p.buf.data() + 8, "AVI ", 4) == 0 || std::memcmp(p.buf.data() + 8, "AVIX", 4) == 0)) {
        return PROBE_SCORE_MAX;
    }
    return 0;
}

const InputFormatRegistrar registrar{InputFormat{
    "avi", "AVI (Audio Video Interleaved)", "avi", "video/x-msvideo", 0, avi_probe,
    [] { return std::make_unique<AviDemuxer>(); }}};

}

}
