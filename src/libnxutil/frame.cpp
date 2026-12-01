#include "libnxutil/frame.hpp"
#include "libnxutil/error.hpp"
#include "libnxutil/pixfmt.hpp"
#include "libnxutil/samplefmt.hpp"

namespace nx {

int Frame::get_buffer() {
    for (auto &plane : data) {
        plane.clear();
    }
    linesize.fill(0);
    if (width > 0 && height > 0) {
        const auto pix = static_cast<PixelFormat>(format);
        switch (pix) {
        case PixelFormat::YUV420P:
        case PixelFormat::YUV422P:
        case PixelFormat::YUV444P: {
            const int cw = pix == PixelFormat::YUV444P ? width : (width + 1) / 2;
            const int ch = pix == PixelFormat::YUV420P ? (height + 1) / 2 : height;
            linesize[0] = width;
            linesize[1] = linesize[2] = cw;
            data[0].assign(static_cast<std::size_t>(width) * height, 0);
            data[1].assign(static_cast<std::size_t>(cw) * ch, 128);
            data[2].assign(static_cast<std::size_t>(cw) * ch, 128);
            return 0;
        }
        case PixelFormat::NV12:
            linesize[0] = width;
            linesize[1] = width + (width & 1);
            data[0].assign(static_cast<std::size_t>(width) * height, 0);
            data[1].assign(static_cast<std::size_t>(linesize[1]) * ((height + 1) / 2), 128);
            return 0;
        case PixelFormat::PAL8:
            linesize[0] = width;
            data[0].assign(static_cast<std::size_t>(width) * height, 0);
            data[1].assign(256 * 4, 0);
            return 0;
        case PixelFormat::NONE:
            return ERROR_EINVAL;
        default: {
            const int bpp = pix_fmt_bytes_per_pixel(pix);
            if (bpp == 0) {
                return ERROR_EINVAL;
            }
            linesize[0] = width * bpp;
            data[0].assign(static_cast<std::size_t>(linesize[0]) * height, 0);
            return 0;
        }
        }
    }
    if (nb_samples > 0 && ch_layout.nb_channels > 0) {
        const auto fmt = static_cast<SampleFormat>(format);
        const int bytes = get_bytes_per_sample(fmt);
        if (bytes == 0) {
            return ERROR_EINVAL;
        }
        if (sample_fmt_is_planar(fmt)) {
            if (ch_layout.nb_channels > NUM_DATA_POINTERS) {
                return ERROR_PATCHWELCOME;
            }
            for (int c = 0; c < ch_layout.nb_channels; ++c) {
                linesize[static_cast<std::size_t>(c)] = bytes * nb_samples;
                data[static_cast<std::size_t>(c)].assign(static_cast<std::size_t>(bytes) * nb_samples, 0);
            }
        } else {
            linesize[0] = bytes * nb_samples * ch_layout.nb_channels;
            data[0].assign(static_cast<std::size_t>(linesize[0]), 0);
        }
        return 0;
    }
    return ERROR_EINVAL;
}

void Frame::unref() {
    *this = Frame{};
}

}
