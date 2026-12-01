#pragma once

#include "libnxcodec/codec_id.hpp"
#include "libnxutil/frame.hpp"
#include "libnxutil/pixfmt.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

namespace nx {

class VideotoolboxContext {
public:
    VideotoolboxContext();
    ~VideotoolboxContext();
    VideotoolboxContext(const VideotoolboxContext &) = delete;
    VideotoolboxContext &operator=(const VideotoolboxContext &) = delete;

    static bool hardware_decode_supported(CodecID id);

    int init_h264(const std::vector<std::vector<std::uint8_t>> &sps, const std::vector<std::vector<std::uint8_t>> &pps,
                  PixelFormat sw_format);
    int decode(const std::uint8_t *sample, std::size_t size, std::int64_t pts);
    void wait();
    bool receive(Frame &frame);
    void flush();
    void close();
    bool valid() const;
    int width() const { return width_; }
    int height() const { return height_; }

private:
    struct Session;

    void output(int status, void *image, std::int64_t pts, bool has_pts);

    std::unique_ptr<Session> session_;
    std::mutex mutex_;
    std::deque<Frame> frames_;
    int last_status_ = 0;
    int width_ = 0;
    int height_ = 0;
};

}
