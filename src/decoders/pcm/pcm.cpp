#include "libnxcodec/codec_internal.hpp"

#include <cstring>

namespace nx {

namespace {

std::int16_t alaw2linear(std::uint8_t a) {
    a ^= 0x55;
    const int t = a & 0x7f;
    const int seg = t >> 4;
    int value = (t & 0x0f) << 4;
    value = seg == 0 ? value + 8 : (value + 0x108) << (seg - 1);
    return static_cast<std::int16_t>((a & 0x80) ? value : -value);
}

std::int16_t ulaw2linear(std::uint8_t u) {
    u = static_cast<std::uint8_t>(~u);
    int t = ((u & 0x0f) << 3) + 0x84;
    t <<= (u & 0x70) >> 4;
    return static_cast<std::int16_t>((u & 0x80) ? 0x84 - t : t - 0x84);
}

class PcmDecoder final : public CodecImpl {
public:
    int init(CodecContext &avctx) override {
        if (avctx.sample_rate <= 0 || avctx.ch_layout.nb_channels <= 0) {
            return ERROR_INVALIDDATA;
        }
        switch (avctx.codec_id) {
        case CodecID::PCM_U8:
            avctx.sample_fmt = SampleFormat::U8;
            sample_size_ = 1;
            break;
        case CodecID::PCM_S8:
            avctx.sample_fmt = SampleFormat::U8;
            sample_size_ = 1;
            break;
        case CodecID::PCM_S16LE:
        case CodecID::PCM_S16BE:
            avctx.sample_fmt = SampleFormat::S16;
            sample_size_ = 2;
            break;
        case CodecID::PCM_S24LE:
            avctx.sample_fmt = SampleFormat::S32;
            sample_size_ = 3;
            break;
        case CodecID::PCM_S32LE:
            avctx.sample_fmt = SampleFormat::S32;
            sample_size_ = 4;
            break;
        case CodecID::PCM_F32LE:
            avctx.sample_fmt = SampleFormat::FLT;
            sample_size_ = 4;
            break;
        case CodecID::PCM_F64LE:
            avctx.sample_fmt = SampleFormat::DBL;
            sample_size_ = 8;
            break;
        case CodecID::PCM_ALAW:
        case CodecID::PCM_MULAW:
            avctx.sample_fmt = SampleFormat::S16;
            sample_size_ = 1;
            break;
        default:
            return ERROR_PATCHWELCOME;
        }
        return 0;
    }

    int decode(CodecContext &avctx, Frame &frame, int &got_frame, const Packet &pkt) override {
        got_frame = 0;
        const int channels = avctx.ch_layout.nb_channels;
        const int samples = pkt.size() / (sample_size_ * channels);
        if (samples <= 0) {
            return pkt.size();
        }
        frame.nb_samples = samples;
        frame.format = static_cast<int>(avctx.sample_fmt);
        frame.sample_rate = avctx.sample_rate;
        frame.ch_layout = avctx.ch_layout;
        const int ret = frame.get_buffer();
        if (ret < 0) {
            return ret;
        }
        const std::uint8_t *src = pkt.data.data();
        std::uint8_t *dst = frame.data[0].data();
        const int n = samples * channels;
        switch (avctx.codec_id) {
        case CodecID::PCM_U8:
        case CodecID::PCM_S16LE:
        case CodecID::PCM_S32LE:
        case CodecID::PCM_F32LE:
        case CodecID::PCM_F64LE:
            std::memcpy(dst, src, static_cast<std::size_t>(n) * sample_size_);
            break;
        case CodecID::PCM_S8:
            for (int i = 0; i < n; ++i) {
                dst[i] = static_cast<std::uint8_t>(src[i] ^ 0x80);
            }
            break;
        case CodecID::PCM_S16BE:
            for (int i = 0; i < n; ++i) {
                dst[i * 2] = src[i * 2 + 1];
                dst[i * 2 + 1] = src[i * 2];
            }
            break;
        case CodecID::PCM_S24LE:
            for (int i = 0; i < n; ++i) {
                const std::uint32_t v = static_cast<std::uint32_t>(src[i * 3]) << 8 | static_cast<std::uint32_t>(src[i * 3 + 1]) << 16 |
                                        static_cast<std::uint32_t>(src[i * 3 + 2]) << 24;
                std::memcpy(dst + i * 4, &v, 4);
            }
            break;
        case CodecID::PCM_ALAW:
        case CodecID::PCM_MULAW:
            for (int i = 0; i < n; ++i) {
                const std::int16_t v = avctx.codec_id == CodecID::PCM_ALAW ? alaw2linear(src[i]) : ulaw2linear(src[i]);
                std::memcpy(dst + i * 2, &v, 2);
            }
            break;
        default:
            return ERROR_BUG;
        }
        frame.duration = samples;
        got_frame = 1;
        return pkt.size();
    }

private:
    int sample_size_ = 1;
};

Codec pcm_codec(const char *name, const char *long_name, CodecID id) {
    return Codec{name, long_name, MediaType::AUDIO, id, 0, [] { return std::make_unique<PcmDecoder>(); }};
}

const CodecRegistrar pcm_u8{pcm_codec("pcm_u8", "uncompressed PCM, 8-bit unsigned", CodecID::PCM_U8)};
const CodecRegistrar pcm_s8{pcm_codec("pcm_s8", "uncompressed PCM, 8-bit signed", CodecID::PCM_S8)};
const CodecRegistrar pcm_s16le{pcm_codec("pcm_s16le", "uncompressed PCM, 16-bit signed, little-endian", CodecID::PCM_S16LE)};
const CodecRegistrar pcm_s16be{pcm_codec("pcm_s16be", "uncompressed PCM, 16-bit signed, big-endian", CodecID::PCM_S16BE)};
const CodecRegistrar pcm_s24le{pcm_codec("pcm_s24le", "uncompressed PCM, 24-bit signed, little-endian", CodecID::PCM_S24LE)};
const CodecRegistrar pcm_s32le{pcm_codec("pcm_s32le", "uncompressed PCM, 32-bit signed, little-endian", CodecID::PCM_S32LE)};
const CodecRegistrar pcm_f32le{pcm_codec("pcm_f32le", "uncompressed PCM, 32-bit float, little-endian", CodecID::PCM_F32LE)};
const CodecRegistrar pcm_f64le{pcm_codec("pcm_f64le", "uncompressed PCM, 64-bit float, little-endian", CodecID::PCM_F64LE)};
const CodecRegistrar pcm_alaw{pcm_codec("pcm_alaw", "G.711 A-law", CodecID::PCM_ALAW)};
const CodecRegistrar pcm_mulaw{pcm_codec("pcm_mulaw", "G.711 mu-law", CodecID::PCM_MULAW)};

}

}
