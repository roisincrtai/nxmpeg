#include "libnxcodec/codec_desc.hpp"

#include <array>

namespace nx {

namespace {

constexpr CodecDescriptor kDescriptors[] = {
    {CodecID::MSVIDEO1, MediaType::VIDEO, "msvideo1", "Microsoft Video 1 (CRAM)", CODEC_PROP_LOSSY},
    {CodecID::H264, MediaType::VIDEO, "h264", "H.264 Advanced Video Coding", CODEC_PROP_LOSSY},
    {CodecID::BINKVIDEO, MediaType::VIDEO, "binkvideo", "Bink video", CODEC_PROP_LOSSY},
    {CodecID::PCM_U8, MediaType::AUDIO, "pcm_u8", "uncompressed PCM, 8-bit unsigned", CODEC_PROP_LOSSLESS},
    {CodecID::PCM_S8, MediaType::AUDIO, "pcm_s8", "uncompressed PCM, 8-bit signed", CODEC_PROP_LOSSLESS},
    {CodecID::PCM_S16LE, MediaType::AUDIO, "pcm_s16le", "uncompressed PCM, 16-bit signed, little-endian", CODEC_PROP_LOSSLESS},
    {CodecID::PCM_S16BE, MediaType::AUDIO, "pcm_s16be", "uncompressed PCM, 16-bit signed, big-endian", CODEC_PROP_LOSSLESS},
    {CodecID::PCM_S24LE, MediaType::AUDIO, "pcm_s24le", "uncompressed PCM, 24-bit signed, little-endian", CODEC_PROP_LOSSLESS},
    {CodecID::PCM_S32LE, MediaType::AUDIO, "pcm_s32le", "uncompressed PCM, 32-bit signed, little-endian", CODEC_PROP_LOSSLESS},
    {CodecID::PCM_F32LE, MediaType::AUDIO, "pcm_f32le", "uncompressed PCM, 32-bit float, little-endian", CODEC_PROP_LOSSLESS},
    {CodecID::PCM_F64LE, MediaType::AUDIO, "pcm_f64le", "uncompressed PCM, 64-bit float, little-endian", CODEC_PROP_LOSSLESS},
    {CodecID::PCM_ALAW, MediaType::AUDIO, "pcm_alaw", "G.711 A-law", CODEC_PROP_LOSSY},
    {CodecID::PCM_MULAW, MediaType::AUDIO, "pcm_mulaw", "G.711 mu-law", CODEC_PROP_LOSSY},
    {CodecID::AAC, MediaType::AUDIO, "aac", "MPEG-4 Advanced Audio Coding", CODEC_PROP_LOSSY},
    {CodecID::MIDI, MediaType::AUDIO, "midi", "Standard MIDI file", 0},
    {CodecID::BINKAUDIO_RDFT, MediaType::AUDIO, "binkaudio_rdft", "Bink Audio (RDFT)", CODEC_PROP_LOSSY},
    {CodecID::BINKAUDIO_DCT, MediaType::AUDIO, "binkaudio_dct", "Bink Audio (DCT)", CODEC_PROP_LOSSY},
    {CodecID::TEXT, MediaType::SUBTITLE, "text", "plain UTF-8 subtitles", CODEC_PROP_TEXT_SUB},
    {CodecID::MOV_TEXT, MediaType::SUBTITLE, "mov_text", "3GPP timed text subtitles", CODEC_PROP_TEXT_SUB},
    {CodecID::SUBRIP, MediaType::SUBTITLE, "subrip", "SubRip (.srt) subtitles", CODEC_PROP_TEXT_SUB},
};

}

const CodecDescriptor *codec_descriptor_get(CodecID id) {
    for (const auto &d : kDescriptors) {
        if (d.id == id) {
            return &d;
        }
    }
    return nullptr;
}

const CodecDescriptor *codec_descriptor_get_by_name(std::string_view name) {
    for (const auto &d : kDescriptors) {
        if (d.name == name) {
            return &d;
        }
    }
    return nullptr;
}

std::string_view codec_get_name(CodecID id) {
    const CodecDescriptor *d = codec_descriptor_get(id);
    return d ? d->name : std::string_view("none");
}

MediaType codec_get_type(CodecID id) {
    const CodecDescriptor *d = codec_descriptor_get(id);
    return d ? d->type : MediaType::UNKNOWN;
}

}
