#pragma once

#include "libnxutil/frame.hpp"
#include "libnxutil/pixfmt.hpp"

#include <cstdint>
#include <memory>

#if defined(__APPLE__)
#include <CoreVideo/CoreVideo.h>
#endif

namespace nx {

std::uint32_t map_videotoolbox_format_from_pixfmt(PixelFormat format);
PixelFormat map_videotoolbox_format_to_pixfmt(std::uint32_t cv_format);

#if defined(__APPLE__)
CVPixelBufferRef videotoolbox_pixel_buffer(const Frame &frame);
std::shared_ptr<void> videotoolbox_retain_pixel_buffer(CVPixelBufferRef buffer);
#endif

int videotoolbox_device_create();
int videotoolbox_transfer_get_formats(const Frame &frame, std::vector<PixelFormat> &formats);
int videotoolbox_transfer_data_from(Frame &dst, const Frame &src);

}
