#include "libnxcodec/nxcodec.hpp"
#include "libnxformat/nxformat.hpp"
#include "libnxutil/error.hpp"
#include "libnxutil/plugin.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int failures = 0;

void check(bool condition, const std::string &what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

bool is_movie(const std::filesystem::path &path) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    char magic[4] = {};
    std::ifstream in(path, std::ios::binary);
    return extension == ".bik" && in.read(magic, sizeof magic) && std::string(magic, sizeof magic) == "BIKi";
}

std::unique_ptr<nx::CodecContext> open_decoder(const nx::Stream &st) {
    auto ctx = nx::CodecContext::alloc_context3(nx::find_decoder(st.codecpar.codec_id));
    nx::parameters_to_context(*ctx, st.codecpar);
    ctx->pkt_timebase = st.time_base;
    return ctx->open2() >= 0 ? std::move(ctx) : nullptr;
}

void test_movie(const std::filesystem::path &path) {
    const std::string name = path.filename().string();
    std::unique_ptr<nx::FormatContext> fmt;
    const int ret = nx::FormatContext::open_input(fmt, path.string());
    check(ret >= 0, name + " opens: " + nx::err2str(ret));
    if (!fmt) {
        return;
    }
    std::vector<std::unique_ptr<nx::CodecContext>> decoders;
    for (const auto &st : fmt->streams) {
        decoders.push_back(open_decoder(*st));
        check(decoders.back() != nullptr, name + " has its decoders");
        if (!decoders.back()) {
            return;
        }
    }
    const nx::Stream &video = *fmt->streams[0];
    std::vector<std::int64_t> next(fmt->streams.size(), 0);
    int errors = 0;
    int misplaced = 0;
    nx::Packet pkt;
    while (fmt->read_frame(pkt) >= 0) {
        const std::size_t index = static_cast<std::size_t>(pkt.stream_index);
        nx::Frame frame;
        if (decoders[index]->send_packet(&pkt) < 0 || decoders[index]->receive_frame(frame) < 0) {
            ++errors;
            continue;
        }
        misplaced += frame.pts != next[index];
        next[index] = frame.pts + (index == 0 ? 1 : frame.nb_samples);
    }
    check(errors == 0, name + " decodes without errors");
    check(misplaced == 0, name + " has no gaps");
    check(next[0] == video.nb_frames, name + " has every picture");
    const std::int64_t length = nx::rescale_q(video.duration, video.time_base, nx::TIME_BASE_Q);
    for (std::size_t i = 1; i < next.size(); ++i) {
        const std::int64_t sound = nx::rescale_q(next[i], fmt->streams[i]->time_base, nx::TIME_BASE_Q);
        check(std::abs(sound - length) < 1000, name + " has sound as long as its pictures");
    }
}

}

int main(int argc, char **argv) {
    if (argc < 2 || !std::filesystem::is_directory(argv[1])) {
        return 77;
    }
    nx::load_plugins(NXMPEG_PLUGIN_DIR);
    int movies = 0;
    for (const auto &entry : std::filesystem::recursive_directory_iterator(argv[1])) {
        if (entry.is_regular_file() && is_movie(entry.path())) {
            test_movie(entry.path());
            ++movies;
        }
    }
    if (movies == 0) {
        return 77;
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("bink_files_tests: %d movies passed\n", movies);
    return 0;
}
