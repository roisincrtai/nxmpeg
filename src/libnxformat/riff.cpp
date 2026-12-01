#include "libnxformat/riff.hpp"

#include <cctype>

namespace nx {

namespace {

constexpr CodecTag kVideoTags[] = {
    {CodecID::MSVIDEO1, MKTAG('C', 'R', 'A', 'M')},
    {CodecID::MSVIDEO1, MKTAG('M', 'S', 'V', 'C')},
    {CodecID::MSVIDEO1, MKTAG('m', 's', 'v', 'c')},
    {CodecID::MSVIDEO1, MKTAG('W', 'H', 'A', 'M')},
    {CodecID::MSVIDEO1, MKTAG('w', 'h', 'a', 'm')},
    {CodecID::MSVIDEO1, MKTAG('c', 'r', 'a', 'm')},
    {CodecID::MSRLE, MKTAG('m', 'r', 'l', 'e')},
    {CodecID::MSRLE, MKTAG(1, 0, 0, 0)},
    {CodecID::MSRLE, MKTAG(2, 0, 0, 0)},
    {CodecID::CINEPAK, MKTAG('c', 'v', 'i', 'd')},
    {CodecID::INDEO3, MKTAG('I', 'V', '3', '1')},
    {CodecID::INDEO3, MKTAG('I', 'V', '3', '2')},
    {CodecID::MJPEG, MKTAG('M', 'J', 'P', 'G')},
    {CodecID::MPEG1VIDEO, MKTAG('m', 'p', 'g', '1')},
    {CodecID::MPEG2VIDEO, MKTAG('m', 'p', 'g', '2')},
    {CodecID::MPEG2VIDEO, MKTAG('M', 'P', 'G', '2')},
    {CodecID::MPEG4, MKTAG('F', 'M', 'P', '4')},
    {CodecID::MPEG4, MKTAG('D', 'I', 'V', 'X')},
    {CodecID::MPEG4, MKTAG('D', 'X', '5', '0')},
    {CodecID::MPEG4, MKTAG('X', 'V', 'I', 'D')},
    {CodecID::MPEG4, MKTAG('M', 'P', '4', 'V')},
    {CodecID::MSMPEG4V3, MKTAG('D', 'I', 'V', '3')},
    {CodecID::MSMPEG4V3, MKTAG('M', 'P', '4', '3')},
    {CodecID::WMV1, MKTAG('W', 'M', 'V', '1')},
    {CodecID::WMV2, MKTAG('W', 'M', 'V', '2')},
    {CodecID::WMV3, MKTAG('W', 'M', 'V', '3')},
    {CodecID::VC1, MKTAG('W', 'V', 'C', '1')},
    {CodecID::H264, MKTAG('H', '2', '6', '4')},
    {CodecID::H264, MKTAG('h', '2', '6', '4')},
    {CodecID::H264, MKTAG('X', '2', '6', '4')},
    {CodecID::H264, MKTAG('a', 'v', 'c', '1')},
    {CodecID::HEVC, MKTAG('H', 'E', 'V', 'C')},
    {CodecID::HEVC, MKTAG('h', 'v', 'c', '1')},
    {CodecID::VP8, MKTAG('V', 'P', '8', '0')},
    {CodecID::VP9, MKTAG('V', 'P', '9', '0')},
    {CodecID::AV1, MKTAG('A', 'V', '0', '1')},
    {CodecID::HUFFYUV, MKTAG('H', 'F', 'Y', 'U')},
    {CodecID::FFV1, MKTAG('F', 'F', 'V', '1')},
    {CodecID::DVVIDEO, MKTAG('d', 'v', 's', 'd')},
    {CodecID::RAWVIDEO, MKTAG(0, 0, 0, 0)},
    {CodecID::NONE, 0},
};

constexpr CodecTag kAudioTags[] = {
    {CodecID::PCM_S16LE, 0x0001},
    {CodecID::ADPCM_MS, 0x0002},
    {CodecID::PCM_F32LE, 0x0003},
    {CodecID::PCM_ALAW, 0x0006},
    {CodecID::PCM_MULAW, 0x0007},
    {CodecID::ADPCM_IMA_WAV, 0x0011},
    {CodecID::MP2, 0x0050},
    {CodecID::MP3, 0x0055},
    {CodecID::AAC, 0x00ff},
    {CodecID::WMAV1, 0x0160},
    {CodecID::WMAV2, 0x0161},
    {CodecID::AAC, 0x1610},
    {CodecID::AC3, 0x2000},
    {CodecID::DTS, 0x2001},
    {CodecID::FLAC, 0xf1ac},
    {CodecID::NONE, 0},
};

}

const CodecTag *riff_video_tags() {
    return kVideoTags;
}

const CodecTag *riff_audio_tags() {
    return kAudioTags;
}

CodecID codec_get_id(const CodecTag *tags, std::uint32_t tag) {
    for (const CodecTag *t = tags; t->id != CodecID::NONE; ++t) {
        if (t->tag == tag) {
            return t->id;
        }
    }
    if (tags == kVideoTags && tag == 0) {
        return CodecID::RAWVIDEO;
    }
    return CodecID::NONE;
}

CodecID wav_codec_get_id(std::uint32_t tag, int bits) {
    CodecID id = codec_get_id(kAudioTags, tag);
    if (id == CodecID::PCM_S16LE) {
        switch (bits) {
        case 8:
            return CodecID::PCM_U8;
        case 24:
            return CodecID::PCM_S24LE;
        case 32:
            return CodecID::PCM_S32LE;
        default:
            break;
        }
    }
    if (id == CodecID::PCM_F32LE && bits == 64) {
        return CodecID::PCM_F64LE;
    }
    return id;
}

std::string fourcc2str(std::uint32_t tag) {
    std::string s(4, '.');
    for (int i = 0; i < 4; ++i) {
        const char c = static_cast<char>((tag >> (8 * i)) & 0xff);
        if (std::isprint(static_cast<unsigned char>(c))) {
            s[static_cast<std::size_t>(i)] = c;
        }
    }
    return s;
}

}
