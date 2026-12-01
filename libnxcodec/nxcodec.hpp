#pragma once

#include "libnxcodec/codec.hpp"
#include "libnxcodec/codec_desc.hpp"
#include "libnxcodec/codec_id.hpp"
#include "libnxcodec/codec_par.hpp"
#include "libnxcodec/packet.hpp"
#include "libnxutil/dict.hpp"
#include "libnxutil/frame.hpp"
#include "libnxutil/pixfmt.hpp"
#include "libnxutil/samplefmt.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace nx {

enum class SubtitleType { NONE, BITMAP, TEXT, ASS };

struct SubtitleRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int nb_colors = 0;
    std::array<std::vector<std::uint8_t>, 4> data;
    std::array<int, 4> linesize{};
    SubtitleType type = SubtitleType::NONE;
    std::string text;
    std::string ass;
    int flags = 0;
};

struct Subtitle {
    std::uint16_t format = 0;
    std::uint32_t start_display_time = 0;
    std::uint32_t end_display_time = 0;
    std::vector<SubtitleRect> rects;
    std::int64_t pts = NOPTS_VALUE;
};

void subtitle_free(Subtitle &subtitle);

class CodecImpl;

class CodecContext {
public:
    static std::unique_ptr<CodecContext> alloc_context3(const Codec *codec);
    ~CodecContext();

    int open2(const Dictionary *options = nullptr);
    int send_packet(const Packet *packet);
    int receive_frame(Frame &frame);
    int decode_subtitle2(Subtitle &subtitle, int &got_sub_ptr, const Packet &packet);
    void flush_buffers();

    int get_packet(Packet &packet);

    const Codec *codec = nullptr;
    MediaType codec_type = MediaType::UNKNOWN;
    CodecID codec_id = CodecID::NONE;
    std::uint32_t codec_tag = 0;
    std::int64_t bit_rate = 0;
    std::vector<std::uint8_t> extradata;
    Rational time_base{0, 1};
    Rational pkt_timebase{0, 1};
    Rational framerate{0, 1};

    int width = 0;
    int height = 0;
    PixelFormat pix_fmt = PixelFormat::NONE;
    Rational sample_aspect_ratio{0, 1};
    int bits_per_coded_sample = 0;
    int bits_per_raw_sample = 0;

    int sample_rate = 0;
    SampleFormat sample_fmt = SampleFormat::NONE;
    ChannelLayout ch_layout;
    int block_align = 0;
    int frame_size = 0;

    int profile = -1;
    int level = -1;

    PixelFormat sw_pix_fmt = PixelFormat::NONE;
    std::shared_ptr<HWDeviceContext> hw_device_ctx;
    std::shared_ptr<HWFramesContext> hw_frames_ctx;

private:
    explicit CodecContext(const Codec *codec);

    std::unique_ptr<CodecImpl> impl_;
    std::deque<Packet> queue_;
    bool draining_ = false;
    bool opened_ = false;
};

int parameters_to_context(CodecContext &context, const CodecParameters &parameters);
int parameters_from_context(CodecParameters &parameters, const CodecContext &context);

}
