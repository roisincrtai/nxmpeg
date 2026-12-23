#include "libnxcodec/nxcodec.hpp"
#include "libnxdevice/nxdevice.hpp"
#include "libnxfilter/nxfilter.hpp"
#include "libnxformat/nxformat.hpp"
#include "libnxresample/nxresample.hpp"
#include "libnxutil/dict.hpp"
#include "libnxutil/error.hpp"
#include "libnxutil/plugin.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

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

double sine_snr(nx::ResampleFilter filter, bool use_filter) {
    const int in_rate = 44100;
    const int out_rate = 48000;
    const double frequency = 1000.0;
    const double pi = 3.14159265358979323846;
    auto swr = nx::ResampleContext::alloc_set_opts2(nx::channel_layout_default(1), nx::SampleFormat::FLT, out_rate,
                                                    nx::channel_layout_default(1), nx::SampleFormat::FLT, in_rate);
    if (use_filter) {
        check(swr->set_filter(filter, 32, 0.9) == 0, "resampler filter is accepted");
    }
    check(swr->init() >= 0, "resampler initialises for the sine");
    std::vector<float> output;
    const int block = 441;
    for (int start = 0; start < in_rate; start += block) {
        nx::Frame in;
        in.nb_samples = block;
        in.format = static_cast<int>(nx::SampleFormat::FLT);
        in.sample_rate = in_rate;
        in.ch_layout = nx::channel_layout_default(1);
        in.get_buffer();
        for (int i = 0; i < block; ++i) {
            const float v = static_cast<float>(0.5 * std::sin(2.0 * pi * frequency * (start + i) / in_rate));
            std::memcpy(in.data[0].data() + static_cast<std::size_t>(i) * 4, &v, 4);
        }
        nx::Frame out;
        const int made = swr->convert_frame(out, &in);
        for (int i = 0; i < made; ++i) {
            float v = 0.0f;
            std::memcpy(&v, out.data[0].data() + static_cast<std::size_t>(i) * 4, 4);
            output.push_back(v);
        }
    }
    nx::Frame tail;
    const int made = swr->convert_frame(tail, nullptr);
    for (int i = 0; i < made; ++i) {
        float v = 0.0f;
        std::memcpy(&v, tail.data[0].data() + static_cast<std::size_t>(i) * 4, 4);
        output.push_back(v);
    }
    check(std::abs(static_cast<int>(output.size()) - out_rate) <= 2, "one second in gives one second out: " + std::to_string(output.size()));
    double signal = 0.0;
    double noise = 0.0;
    for (std::size_t n = 2000; n + 2000 < output.size(); ++n) {
        const double expected = 0.5 * std::sin(2.0 * pi * frequency * static_cast<double>(n) / out_rate);
        signal += expected * expected;
        noise += (output[n] - expected) * (output[n] - expected);
    }
    return 10.0 * std::log10(signal / std::max(noise, 1e-30));
}

void test_resample_quality() {
    const double linear = sine_snr(nx::ResampleFilter::LINEAR, false);
    const double sinc = sine_snr(nx::ResampleFilter::SINC, true);
    std::printf("  44.1 kHz to 48 kHz, 1 kHz sine: linear %.1f dB, sinc %.1f dB\n", linear, sinc);
    check(linear > 40.0, "linear resampling keeps a 1 kHz sine above 40 dB");
    check(sinc > 90.0, "sinc resampling keeps a 1 kHz sine above 90 dB");
    auto swr = nx::ResampleContext::alloc_set_opts2(nx::channel_layout_default(1), nx::SampleFormat::FLT, 48000,
                                                    nx::channel_layout_default(1), nx::SampleFormat::FLT, 44100);
    check(swr->set_filter(nx::ResampleFilter::SINC, 1, 0.9) == nx::ERROR_EINVAL, "too short a filter is refused");
    check(swr->set_filter(nx::ResampleFilter::SINC, 32, 1.5) == nx::ERROR_EINVAL, "a cutoff above Nyquist is refused");
}

void test_audio_devices() {
    check(nx::find_device("anull") != nullptr, "anull device registered");
    std::atomic<int> calls{0};
    nx::DeviceParameters parameters;
    parameters.type = nx::MediaType::AUDIO;
    parameters.sample_rate = 48000;
    parameters.sample_fmt = nx::SampleFormat::FLT;
    parameters.ch_layout = nx::channel_layout_default(2);
    parameters.buffer_size = 256;
    parameters.render = [&](float *samples, int frames, int channels) {
        std::fill(samples, samples + static_cast<std::ptrdiff_t>(frames) * channels, 0.0f);
        calls.fetch_add(1);
    };
    std::unique_ptr<nx::DeviceContext> null_device;
    check(nx::DeviceContext::open(null_device, nx::find_device("anull"), parameters) == 0, "anull opens with a render callback");
    for (int i = 0; i < 200 && calls.load() < 3; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(calls.load() >= 3, "anull pulls audio from the render callback");
    check(null_device && null_device->status().running && null_device->status().sample_rate == 48000, "anull reports its state");
    if (null_device) {
        null_device->stop();
        check(!null_device->status().running, "anull stops");
    }
    null_device.reset();

    nx::DeviceParameters push;
    push.type = nx::MediaType::AUDIO;
    std::unique_ptr<nx::DeviceContext> pushed;
    check(nx::DeviceContext::open(pushed, nx::find_device("anull"), push) == 0, "anull opens without a callback");
    nx::Frame frame;
    frame.nb_samples = 64;
    frame.format = static_cast<int>(nx::SampleFormat::S16);
    frame.sample_rate = 48000;
    frame.ch_layout = nx::channel_layout_default(2);
    frame.get_buffer();
    check(pushed && pushed->write_frame(frame) == 0, "anull accepts frames");

#if defined(__APPLE__)
    const nx::Device *toolbox = nx::find_device("audiotoolbox");
    check(toolbox != nullptr && toolbox->type == nx::MediaType::AUDIO, "audiotoolbox device registered");
    calls.store(0);
    std::unique_ptr<nx::DeviceContext> output;
    const int opened = nx::DeviceContext::open(output, toolbox, parameters);
    if (opened < 0) {
        std::printf("  audiotoolbox: no output device (%s), not checked\n", nx::err2str(opened).c_str());
        return;
    }
    for (int i = 0; i < 400 && calls.load() < 3; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const nx::DeviceStatus status = output->status();
    std::printf("  audiotoolbox: %s, %d Hz, %d channels, %d frames per buffer, %.1f ms latency\n", status.endpoint.c_str(),
                status.sample_rate, status.channels, status.buffer_size, status.latency * 1000.0);
    check(calls.load() >= 3, "audiotoolbox pulls audio from the render callback");
    check(status.running && status.sample_rate == 48000 && status.channels == 2 && status.frames > 0, "audiotoolbox reports its state");
    check(status.latency > 0.0 && status.latency < 1.0, "audiotoolbox reports a latency");
    check(output->stop() == 0 && !output->status().running, "audiotoolbox stops");
    const int after = calls.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    check(calls.load() == after, "a stopped device pulls nothing");
    check(output->start() == 0 && output->status().running, "audiotoolbox starts again");
    output.reset();

    std::unique_ptr<nx::DeviceContext> queued;
    check(nx::DeviceContext::open(queued, toolbox, push) == 0, "audiotoolbox opens without a callback");
    if (queued) {
        check(queued->write_frame(frame) == 0, "audiotoolbox accepts frames");
        check(queued->status().sample_rate > 0, "audiotoolbox uses the hardware rate when none is asked");
    }
#endif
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

std::vector<std::uint8_t> midi_song() {
    std::vector<std::uint8_t> b = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96};
    const std::vector<std::uint8_t> track = {
        0x00, 0xc0, 0x00, 0x00, 0xc1, 0x30, 0x00, 0xc2, 0x49, 0x00, 0xb0, 0x0a, 0x14, 0x00, 0xb1, 0x0a, 0x64, 0x00,
        0xb2, 0x0a, 0x40, 0x00, 0xb1, 0x07, 0x5a, 0x00, 0xb0, 0x0b, 0x6e, 0x00, 0x90, 0x3c, 0x64, 0x00, 0x90, 0x40,
        0x5a, 0x00, 0x99, 0x24, 0x6e, 0x0c, 0x89, 0x24, 0x00, 0x0c, 0x99, 0x2a, 0x6e, 0x0c, 0x89, 0x2a, 0x00, 0x0c,
        0x91, 0x30, 0x50, 0x00, 0x99, 0x26, 0x6e, 0x0c, 0x89, 0x26, 0x00, 0x0c, 0x99, 0x2a, 0x6e, 0x0c, 0x89, 0x2a,
        0x00, 0x0c, 0x80, 0x3c, 0x00, 0x00, 0x90, 0x43, 0x6e, 0x00, 0x99, 0x24, 0x6e, 0x0c, 0x89, 0x24, 0x00, 0x0c,
        0xe1, 0x00, 0x50, 0x00, 0x99, 0x24, 0x6e, 0x0c, 0x89, 0x24, 0x00, 0x0c, 0xb0, 0x40, 0x7f, 0x00, 0x99, 0x26,
        0x6e, 0x0c, 0x89, 0x26, 0x00, 0x0c, 0x80, 0x40, 0x00, 0x00, 0x99, 0x2e, 0x6e, 0x0c, 0x89, 0x2e, 0x00, 0x0c,
        0x80, 0x43, 0x00, 0x00, 0x92, 0x48, 0x64, 0x08, 0xb0, 0x40, 0x00, 0x28, 0xb2, 0x01, 0x5a, 0x30, 0x82, 0x48,
        0x00, 0x0c, 0xe1, 0x00, 0x40, 0x1e, 0x81, 0x30, 0x00, 0x06, 0x90, 0x37, 0x46, 0x00, 0x90, 0x3b, 0x46, 0x00,
        0x90, 0x3e, 0x46, 0x60, 0x80, 0x37, 0x00, 0x00, 0x80, 0x3b, 0x00, 0x00, 0x80, 0x3e, 0x00, 0x00, 0xff, 0x2f,
        0x00};
    b.insert(b.end(), {'M', 'T', 'r', 'k', 0, 0, 0, static_cast<std::uint8_t>(track.size())});
    b.insert(b.end(), track.begin(), track.end());
    return b;
}

const std::vector<double> kSongTones = {
    0.052468, 0.045889, 0.043720, 0.038014, 0.032449, 0.041000, 0.034832, 0.035167, 0.032179, 0.028476, 0.057578,
    0.053808, 0.050714, 0.057383, 0.055320, 0.048447, 0.041554, 0.039396, 0.038895, 0.033611, 0.036173, 0.044629,
    0.040656, 0.039489, 0.038835, 0.038316, 0.037930, 0.037826, 0.037755, 0.037056, 0.026864, 0.019138, 0.017971,
    0.018484, 0.016615, 0.023017, 0.020220, 0.017601, 0.016316, 0.013526, 0.013375, 0.011459, 0.010912, 0.010090,
    0.009608, 0.006598, 0.003767, 0.001918, 0.000930, 0.000573, 0.000313, 0.000210, 0.000155, 0.000126, 0.000104,
    0.000090, 0.000076, 0.000067, 0.000055, 0.000049, 0.000042, 0.000037, 0.000031, 0.000027, 0.000023, 0.000020,
    0.000017, 0.000015, 0.000013, 0.000011, 0.000009, 0.000008, 0.000007, 0.000006, 0.000006, 0.000006, 0.000005};
const std::vector<double> kSongBank = {
    0.166696, 0.100532, 0.045895, 0.035587, 0.030085, 0.134291, 0.053668, 0.046103, 0.041338, 0.036928, 0.172079,
    0.101605, 0.118745, 0.153837, 0.048909, 0.132116, 0.045485, 0.054206, 0.065665, 0.056037, 0.066020, 0.088085,
    0.092763, 0.092735, 0.093550, 0.091563, 0.093993, 0.092275, 0.093654, 0.090969, 0.044708, 0.032692, 0.025786,
    0.026849, 0.025577, 0.030819, 0.029354, 0.024229, 0.024169, 0.020916, 0.018902, 0.016753, 0.015658, 0.013434,
    0.013258, 0.009887, 0.005979, 0.004033, 0.002852, 0.002214, 0.001890, 0.001717, 0.001499, 0.001216, 0.001199,
    0.001075, 0.001092, 0.001068, 0.001072, 0.000929, 0.000789, 0.000756, 0.000663, 0.000583, 0.000566, 0.000431,
    0.000363, 0.000362, 0.000322, 0.000284, 0.000297, 0.000263, 0.000222, 0.000242, 0.000229, 0.000195, 0.000197,
    0.000178, 0.000157, 0.000142, 0.000130, 0.000097, 0.000097, 0.000079, 0.000068};

void check_song(const char *bank, const std::vector<double> &expected, const std::string &what) {
    auto fmt = open_memory(midi_song(), "song.mid");
    if (!fmt) {
        return;
    }
    const nx::Stream &st = *fmt->streams[0];
    auto ctx = nx::CodecContext::alloc_context3(nx::find_decoder(st.codecpar.codec_id));
    nx::parameters_to_context(*ctx, st.codecpar);
    nx::Dictionary options;
    if (bank != nullptr) {
        options.set("sound_bank", bank);
    }
    if (ctx->open2(&options) < 0) {
        check(false, what + ": the decoder opens");
        return;
    }
    nx::Packet pkt;
    fmt->read_frame(pkt);
    ctx->send_packet(&pkt);
    ctx->send_packet(nullptr);
    nx::Frame frame;
    std::vector<double> blocks;
    double sum = 0.0;
    int in_block = 0;
    while (ctx->receive_frame(frame) >= 0) {
        const auto *p = reinterpret_cast<const float *>(frame.data[0].data());
        for (int i = 0; i < frame.nb_samples; ++i) {
            sum += static_cast<double>(p[i * 2]) * p[i * 2] + static_cast<double>(p[i * 2 + 1]) * p[i * 2 + 1];
            if (++in_block == 2205) {
                blocks.push_back(std::sqrt(sum / 4410.0));
                sum = 0.0;
                in_block = 0;
            }
        }
    }
    check(blocks.size() == expected.size(), what + ": " + std::to_string(blocks.size()) + " blocks of 50 ms, expected " +
                                                std::to_string(expected.size()));
    int off = 0;
    for (std::size_t i = 0; i < std::min(blocks.size(), expected.size()); ++i) {
        if (std::fabs(blocks[i] - expected[i]) > 2e-6 + expected[i] * 1e-4) {
            if (++off <= 3) {
                std::fprintf(stderr, "%s: block %zu is %.6f, expected %.6f\n", what.c_str(), i, blocks[i], expected[i]);
            }
        }
    }
    check(off == 0, what + ": the song sounds as before");
}

void test_midi_song() {
    check_song("", kSongTones, "midi song with the built-in tones");
    const char *bank = "/System/Library/Components/CoreAudio.component/Contents/Resources/gs_instruments.dls";
    if (std::FILE *file = std::fopen(bank, "rb")) {
        std::fclose(file);
        check_song(bank, kSongBank, "midi song with the macOS sound bank");
    }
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
    test_resample_quality();
    test_audio_devices();
    test_srt();
    test_midi();
    test_midi_song();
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
