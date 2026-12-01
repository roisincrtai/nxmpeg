#include "libnxcodec/codec_internal.hpp"

#include <algorithm>
#include <string>

namespace nx {

namespace {

std::string strip_markup(const std::string &text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '<') {
            const auto close = text.find('>', i);
            if (close != std::string::npos) {
                i = close;
                continue;
            }
        }
        if (c == '{' && i + 1 < text.size() && text[i + 1] == '\\') {
            const auto close = text.find('}', i);
            if (close != std::string::npos) {
                i = close;
                continue;
            }
        }
        out.push_back(c);
    }
    return out;
}

class SubripDecoder final : public CodecImpl {
public:
    explicit SubripDecoder(bool length_prefixed = false) : length_prefixed_(length_prefixed) {}

    int decode_subtitle(CodecContext &avctx, Subtitle &sub, int &got_sub, const Packet &pkt) override {
        got_sub = 0;
        if (pkt.data.empty()) {
            return 0;
        }
        const Rational tb = avctx.pkt_timebase.den != 0 ? avctx.pkt_timebase : Rational{1, 1000};
        sub.format = 1;
        sub.start_display_time = 0;
        sub.end_display_time = static_cast<std::uint32_t>(std::max<std::int64_t>(0, rescale_q(pkt.duration, tb, {1, 1000})));
        if (pkt.pts != NOPTS_VALUE) {
            sub.pts = rescale_q(pkt.pts, tb, TIME_BASE_Q);
        }
        std::string text(pkt.data.begin(), pkt.data.end());
        if (length_prefixed_) {
            if (pkt.data.size() < 2) {
                return pkt.size();
            }
            const std::size_t length = std::min<std::size_t>((pkt.data[0] << 8) | pkt.data[1], pkt.data.size() - 2);
            text.assign(pkt.data.begin() + 2, pkt.data.begin() + 2 + static_cast<std::ptrdiff_t>(length));
            if (text.empty()) {
                return pkt.size();
            }
        }
        SubtitleRect rect;
        rect.type = SubtitleType::TEXT;
        rect.text = strip_markup(text);
        sub.rects.push_back(std::move(rect));
        got_sub = 1;
        return pkt.size();
    }

private:
    bool length_prefixed_;
};

Codec text_codec(const char *name, const char *long_name, CodecID id) {
    return Codec{name, long_name, MediaType::SUBTITLE, id, 0, [] { return std::make_unique<SubripDecoder>(); }};
}

const CodecRegistrar subrip{text_codec("subrip", "SubRip (.srt) subtitles", CodecID::SUBRIP)};
const CodecRegistrar text{text_codec("text", "plain UTF-8 subtitles", CodecID::TEXT)};
const CodecRegistrar mov_text{Codec{"mov_text", "3GPP timed text subtitles", MediaType::SUBTITLE, CodecID::MOV_TEXT, 0,
                                    [] { return std::make_unique<SubripDecoder>(true); }}};

}

}
