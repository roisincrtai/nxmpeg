#pragma once

#include "libnxcodec/codec_par.hpp"
#include "libnxcodec/packet.hpp"
#include "libnxformat/nxio.hpp"
#include "libnxutil/dict.hpp"
#include "libnxutil/rational.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nx {

constexpr int PROBE_SCORE_MAX = 100;
constexpr int PROBE_SCORE_MIME = 75;
constexpr int PROBE_SCORE_EXTENSION = 50;
constexpr int PROBE_SCORE_RETRY = 25;
constexpr int PROBE_BUF_MIN = 2048;
constexpr int PROBE_BUF_MAX = 1 << 20;

constexpr int DISPOSITION_DEFAULT = 1 << 0;
constexpr int DISPOSITION_DUB = 1 << 1;
constexpr int DISPOSITION_ORIGINAL = 1 << 2;
constexpr int DISPOSITION_COMMENT = 1 << 3;
constexpr int DISPOSITION_FORCED = 1 << 6;
constexpr int DISPOSITION_HEARING_IMPAIRED = 1 << 7;
constexpr int DISPOSITION_ATTACHED_PIC = 1 << 10;

constexpr int SEEK_FLAG_BACKWARD = 1;
constexpr int SEEK_FLAG_BYTE = 2;
constexpr int SEEK_FLAG_ANY = 4;

constexpr int FMT_NOFILE = 0x0001;
constexpr int FMT_GENERIC_INDEX = 0x0100;

struct ProbeData {
    std::string filename;
    std::vector<std::uint8_t> buf;
    int buf_size() const noexcept { return static_cast<int>(buf.size()); }
};

struct Stream {
    int index = 0;
    int id = 0;
    CodecParameters codecpar;
    Rational time_base{0, 1};
    std::int64_t start_time = NOPTS_VALUE;
    std::int64_t duration = NOPTS_VALUE;
    std::int64_t nb_frames = 0;
    int disposition = 0;
    Rational avg_frame_rate{0, 1};
    Dictionary metadata;
};

class FormatContext;
class DemuxerImpl;

struct InputFormat {
    std::string name;
    std::string long_name;
    std::string extensions;
    std::string mime_type;
    int flags = 0;
    std::function<int(const ProbeData &)> read_probe;
    std::function<std::unique_ptr<DemuxerImpl>()> create;
};

void register_input_format(InputFormat format);
const InputFormat *find_input_format(const std::string &name);
std::vector<const InputFormat *> demuxer_iterate();
const InputFormat *probe_input_format(const ProbeData &probe, int &score);

struct InputFormatRegistrar {
    explicit InputFormatRegistrar(InputFormat format) { register_input_format(std::move(format)); }
};

class FormatContext {
public:
    static int open_input(std::unique_ptr<FormatContext> &out, const std::string &url,
                          const InputFormat *fmt = nullptr);
    static int open_input(std::unique_ptr<FormatContext> &out, std::unique_ptr<IOContext> pb,
                          const InputFormat *fmt = nullptr);
    ~FormatContext();

    int find_stream_info();
    int read_frame(Packet &packet);
    int seek_frame(int stream_index, std::int64_t timestamp, int flags);
    int find_best_stream(MediaType type, int wanted_stream = -1, int related_stream = -1) const;
    Stream *new_stream();

    const InputFormat *iformat = nullptr;
    std::unique_ptr<IOContext> pb;
    std::vector<std::unique_ptr<Stream>> streams;
    std::string url;
    std::int64_t start_time = NOPTS_VALUE;
    std::int64_t duration = NOPTS_VALUE;
    std::int64_t bit_rate = 0;
    Dictionary metadata;

private:
    FormatContext();

    std::unique_ptr<DemuxerImpl> priv_;
};

void dump_format(const FormatContext &context, std::string &out);

}
