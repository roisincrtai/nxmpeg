#include "libnxcodec/nxcodec.hpp"
#include "libnxfilter/nxfilter.hpp"
#include "libnxformat/nxformat.hpp"
#include "libnxresample/nxresample.hpp"
#include "libnxutil/error.hpp"
#include "libnxutil/plugin.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

void put32(std::vector<std::uint8_t> &b, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        b.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
}

void put16(std::vector<std::uint8_t> &b, std::uint16_t v) {
    b.push_back(static_cast<std::uint8_t>(v));
    b.push_back(static_cast<std::uint8_t>(v >> 8));
}

std::unique_ptr<nx::FormatContext> open_memory(std::vector<std::uint8_t> bytes, const std::string &name) {
    std::unique_ptr<nx::FormatContext> fmt;
    const int ret = nx::FormatContext::open_input(fmt, nx::IOContext::from_memory(std::move(bytes), name));
    check(ret >= 0, name + " opens: " + nx::err2str(ret));
    return fmt;
}

std::unique_ptr<nx::CodecContext> open_decoder(const nx::Stream &st) {
    const nx::Codec *codec = nx::find_decoder(st.codecpar.codec_id);
    check(codec != nullptr, std::string("decoder for ") + std::string(nx::codec_get_name(st.codecpar.codec_id)));
    if (codec == nullptr) {
        return nullptr;
    }
    auto ctx = nx::CodecContext::alloc_context3(codec);
    nx::parameters_to_context(*ctx, st.codecpar);
    ctx->pkt_timebase = st.time_base;
    const int ret = ctx->open2();
    check(ret >= 0, "decoder opens: " + nx::err2str(ret));
    return ret >= 0 ? std::move(ctx) : nullptr;
}

void test_wav() {
    std::vector<std::uint8_t> b;
    const int samples = 800;
    b.insert(b.end(), {'R', 'I', 'F', 'F'});
    put32(b, 36 + samples);
    b.insert(b.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put32(b, 16);
    put16(b, 1);
    put16(b, 1);
    put32(b, 8000);
    put32(b, 8000);
    put16(b, 1);
    put16(b, 8);
    b.insert(b.end(), {'d', 'a', 't', 'a'});
    put32(b, samples);
    for (int i = 0; i < samples; ++i) {
        b.push_back(static_cast<std::uint8_t>(128 + 100 * std::sin(i * 0.2)));
    }
    auto fmt = open_memory(b, "tone.wav");
    if (!fmt) {
        return;
    }
    check(fmt->iformat->name == "wav", "wav demuxer chosen");
    check(fmt->streams.size() == 1 && fmt->streams[0]->codecpar.codec_id == nx::CodecID::PCM_U8, "wav stream is pcm_u8");
    auto dec = open_decoder(*fmt->streams[0]);
    if (!dec) {
        return;
    }
    auto swr = nx::ResampleContext::alloc_set_opts2(nx::channel_layout_default(2), nx::SampleFormat::FLT, 44100,
                                                    dec->ch_layout, dec->sample_fmt, dec->sample_rate);
    check(swr && swr->init() >= 0, "resampler initialises");
    int decoded = 0;
    int converted = 0;
    nx::Packet pkt;
    while (fmt->read_frame(pkt) >= 0) {
        dec->send_packet(&pkt);
        nx::Frame frame;
        while (dec->receive_frame(frame) >= 0) {
            decoded += frame.nb_samples;
            nx::Frame out;
            converted += swr->convert_frame(out, &frame);
        }
    }
    check(decoded == samples, "all wav samples decoded");
    check(converted > samples * 5 && converted < samples * 6, "wav resampled to 44.1 kHz");
}

void test_srt() {
    const std::string text = "1\n00:00:01,000 --> 00:00:02,500\n<i>Hello</i> world\n\n2\n00:00:03,000 --> 00:00:04,000\nSecond\nline\n";
    auto fmt = open_memory(std::vector<std::uint8_t>(text.begin(), text.end()), "captions.srt");
    if (!fmt) {
        return;
    }
    check(fmt->iformat->name == "srt", "srt demuxer chosen");
    auto dec = open_decoder(*fmt->streams[0]);
    if (!dec) {
        return;
    }
    std::vector<nx::Subtitle> subs;
    nx::Packet pkt;
    while (fmt->read_frame(pkt) >= 0) {
        nx::Subtitle sub;
        int got = 0;
        if (dec->decode_subtitle2(sub, got, pkt) >= 0 && got) {
            subs.push_back(sub);
        }
    }
    check(subs.size() == 2, "two subtitles");
    if (subs.size() == 2) {
        check(subs[0].pts == 1000000 && subs[0].end_display_time == 1500, "first cue timing");
        check(subs[0].rects.size() == 1 && subs[0].rects[0].text == "Hello world", "markup stripped");
        check(subs[1].rects[0].text == "Second\nline", "multi-line cue");
    }
}

void test_midi() {
    std::vector<std::uint8_t> b = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96};
    std::vector<std::uint8_t> track = {0x00, 0xc0, 0x00, 0x00, 0x90, 60, 100, 0x60, 0x80, 60, 0, 0x00, 0xff, 0x2f, 0x00};
    b.insert(b.end(), {'M', 'T', 'r', 'k', 0, 0, 0, static_cast<std::uint8_t>(track.size())});
    b.insert(b.end(), track.begin(), track.end());
    auto fmt = open_memory(b, "note.mid");
    if (!fmt) {
        return;
    }
    auto dec = open_decoder(*fmt->streams[0]);
    if (!dec) {
        return;
    }
    nx::Packet pkt;
    fmt->read_frame(pkt);
    dec->send_packet(&pkt);
    dec->send_packet(nullptr);
    nx::Frame frame;
    double peak = 0.0;
    int total = 0;
    int ret = 0;
    while ((ret = dec->receive_frame(frame)) >= 0) {
        const auto *p = reinterpret_cast<const float *>(frame.data[0].data());
        for (int i = 0; i < frame.nb_samples * 2; ++i) {
            peak = std::max(peak, static_cast<double>(std::fabs(p[i])));
        }
        total += frame.nb_samples;
    }
    check(ret == nx::ERROR_EOF, "midi decoder ends");
    check(peak > 0.01, "midi note is audible");
    check(total > 44100 / 2 && total < 44100 * 4, "midi length is plausible");
}

void test_msvideo1_and_filters() {
    nx::CodecParameters par;
    par.codec_type = nx::MediaType::VIDEO;
    par.codec_id = nx::CodecID::MSVIDEO1;
    par.width = 8;
    par.height = 4;
    par.bits_per_coded_sample = 16;
    nx::Stream st;
    st.codecpar = par;
    st.time_base = {1, 15};
    auto dec = open_decoder(st);
    if (!dec) {
        return;
    }
    nx::Packet pkt;
    pkt.data = {0x1f, 0x80, 0x00, 0x00, 0x00, 0x7c, 0xe0, 0x03};
    pkt.pts = 0;
    pkt.flags = nx::PKT_FLAG_KEY;
    check(dec->send_packet(&pkt) >= 0, "msvideo1 packet accepted");
    nx::Frame frame;
    check(dec->receive_frame(frame) >= 0, "msvideo1 frame decoded");
    check(frame.format == static_cast<int>(nx::PixelFormat::RGB555LE) && frame.width == 8, "msvideo1 frame shape");

    auto graph = nx::FilterGraph::alloc();
    nx::FilterContext *src = nullptr;
    nx::FilterContext *scale = nullptr;
    nx::FilterContext *sink = nullptr;
    check(graph->create_filter(&src, nx::get_filter_by_name("buffer"), "in", "") >= 0, "buffer filter");
    check(graph->create_filter(&scale, nx::get_filter_by_name("scale"), "scale", "w=8:h=4:format=bgra:flags=point") >= 0, "scale filter");
    check(graph->create_filter(&sink, nx::get_filter_by_name("buffersink"), "out", "") >= 0, "sink filter");
    graph->link(src, 0, scale, 0);
    graph->link(scale, 0, sink, 0);
    check(graph->config() >= 0, "graph configures");
    check(nx::buffersrc_add_frame(src, &frame) >= 0, "frame enters graph");
    nx::Frame out;
    check(nx::buffersink_get_frame(sink, out) >= 0, "frame leaves graph");
    if (out.data[0].size() >= 8 * 4 * 4) {
        auto pixel = [&](int x, int y) {
            std::uint32_t c = 0;
            std::memcpy(&c, out.data[0].data() + y * out.linesize[0] + x * 4, 4);
            return c & 0x00ffffffu;
        };
        check(pixel(0, 0) == 0x0000ff, "fill block is blue");
        check(pixel(4, 3) == 0xff0000 || pixel(4, 3) == 0x00ff00, "two-colour block has its colours");
    }
}

void decode_file(const char *path) {
    std::unique_ptr<nx::FormatContext> fmt;
    const int ret = nx::FormatContext::open_input(fmt, path);
    check(ret >= 0, std::string(path) + " opens: " + nx::err2str(ret));
    if (!fmt) {
        return;
    }
    std::string info;
    nx::dump_format(*fmt, info);
    std::printf("%s", info.c_str());
    std::vector<std::unique_ptr<nx::CodecContext>> decoders;
    std::vector<int> frames(fmt->streams.size(), 0);
    for (const auto &st : fmt->streams) {
        const nx::Codec *codec = nx::find_decoder(st->codecpar.codec_id);
        std::unique_ptr<nx::CodecContext> ctx;
        if (codec != nullptr && st->codecpar.codec_type != nx::MediaType::SUBTITLE) {
            ctx = nx::CodecContext::alloc_context3(codec);
            nx::parameters_to_context(*ctx, st->codecpar);
            ctx->pkt_timebase = st->time_base;
            if (ctx->open2() < 0) {
                ctx.reset();
            }
        }
        decoders.push_back(std::move(ctx));
    }
    nx::Packet pkt;
    int errors = 0;
    while (fmt->read_frame(pkt) >= 0) {
        auto &ctx = decoders[static_cast<std::size_t>(pkt.stream_index)];
        if (!ctx) {
            continue;
        }
        if (ctx->send_packet(&pkt) < 0) {
            ++errors;
        }
        nx::Frame frame;
        int r = 0;
        while ((r = ctx->receive_frame(frame)) >= 0) {
            ++frames[static_cast<std::size_t>(pkt.stream_index)];
        }
        if (r != nx::ERROR_EAGAIN && r != nx::ERROR_EOF) {
            ++errors;
        }
    }
    for (std::size_t i = 0; i < frames.size(); ++i) {
        std::printf("  stream %zu: %d frames decoded\n", i, frames[i]);
        if (decoders[i]) {
            check(frames[i] > 0, std::string(path) + " stream " + std::to_string(i) + " decodes");
        }
    }
    check(errors == 0, std::string(path) + " decodes without errors");
}

}

int main(int argc, char **argv) {
    const int loaded = nx::load_plugins(NXMPEG_PLUGIN_DIR);
    check(loaded >= 8, "plugins load (" + std::to_string(loaded) + ")");
    check(nx::find_input_format("avi") != nullptr, "avi demuxer registered");
    check(nx::find_decoder(nx::CodecID::MSVIDEO1) != nullptr, "msvideo1 decoder registered");
    test_wav();
    test_srt();
    test_midi();
    test_msvideo1_and_filters();
    for (int i = 1; i < argc; ++i) {
        decode_file(argv[i]);
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("nxmpeg_tests: all checks passed\n");
    return 0;
}
