#include "libnxutil/hwcontext_videotoolbox.hpp"

#include "libnxutil/error.hpp"

#include <cstring>

namespace nx {

#if defined(__APPLE__)

namespace {

constexpr std::uint32_t kNV12 = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
constexpr std::uint32_t kNV12Full = kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;

}

std::uint32_t map_videotoolbox_format_from_pixfmt(PixelFormat format) {
    switch (format) {
    case PixelFormat::NV12:
        return kNV12;
    case PixelFormat::BGRA:
        return kCVPixelFormatType_32BGRA;
    case PixelFormat::YUV420P:
        return kCVPixelFormatType_420YpCbCr8Planar;
    case PixelFormat::YUYV422:
        return kCVPixelFormatType_422YpCbCr8_yuvs;
    default:
        return 0;
    }
}

PixelFormat map_videotoolbox_format_to_pixfmt(std::uint32_t cv_format) {
    switch (cv_format) {
    case kNV12:
    case kNV12Full:
        return PixelFormat::NV12;
    case kCVPixelFormatType_32BGRA:
        return PixelFormat::BGRA;
    case kCVPixelFormatType_420YpCbCr8Planar:
        return PixelFormat::YUV420P;
    case kCVPixelFormatType_422YpCbCr8_yuvs:
        return PixelFormat::YUYV422;
    default:
        return PixelFormat::NONE;
    }
}

CVPixelBufferRef videotoolbox_pixel_buffer(const Frame &frame) {
    if (static_cast<PixelFormat>(frame.format) != PixelFormat::VIDEOTOOLBOX) {
        return nullptr;
    }
    return static_cast<CVPixelBufferRef>(frame.hw_surface.get());
}

std::shared_ptr<void> videotoolbox_retain_pixel_buffer(CVPixelBufferRef buffer) {
    if (buffer == nullptr) {
        return nullptr;
    }
    CVPixelBufferRetain(buffer);
    return std::shared_ptr<void>(buffer, [](void *p) { CVPixelBufferRelease(static_cast<CVPixelBufferRef>(p)); });
}

int videotoolbox_device_create() {
    return 0;
}

int videotoolbox_transfer_get_formats(const Frame &frame, std::vector<PixelFormat> &formats) {
    CVPixelBufferRef buffer = videotoolbox_pixel_buffer(frame);
    if (buffer == nullptr) {
        return ERROR_EINVAL;
    }
    const PixelFormat sw = map_videotoolbox_format_to_pixfmt(CVPixelBufferGetPixelFormatType(buffer));
    if (sw == PixelFormat::NONE) {
        return ERROR_PATCHWELCOME;
    }
    formats.push_back(sw);
    return 0;
}

int videotoolbox_transfer_data_from(Frame &dst, const Frame &src) {
    CVPixelBufferRef buffer = videotoolbox_pixel_buffer(src);
    if (buffer == nullptr) {
        return ERROR_EINVAL;
    }
    const PixelFormat sw = map_videotoolbox_format_to_pixfmt(CVPixelBufferGetPixelFormatType(buffer));
    if (sw == PixelFormat::NONE) {
        return ERROR_PATCHWELCOME;
    }
    dst.unref();
    dst.width = static_cast<int>(CVPixelBufferGetWidth(buffer));
    dst.height = static_cast<int>(CVPixelBufferGetHeight(buffer));
    dst.format = static_cast<int>(sw);
    int ret = dst.get_buffer();
    if (ret < 0) {
        return ret;
    }
    if (CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
        return ERROR_IO;
    }
    const bool planar = CVPixelBufferIsPlanar(buffer);
    const std::size_t planes = planar ? CVPixelBufferGetPlaneCount(buffer) : 1;
    for (std::size_t p = 0; p < planes && p < 3; ++p) {
        const auto *base = static_cast<const std::uint8_t *>(planar ? CVPixelBufferGetBaseAddressOfPlane(buffer, p)
                                                                    : CVPixelBufferGetBaseAddress(buffer));
        const std::size_t stride = planar ? CVPixelBufferGetBytesPerRowOfPlane(buffer, p) : CVPixelBufferGetBytesPerRow(buffer);
        const std::size_t rows = planar ? CVPixelBufferGetHeightOfPlane(buffer, p) : CVPixelBufferGetHeight(buffer);
        const std::size_t dst_stride = static_cast<std::size_t>(dst.linesize[p]);
        const std::size_t dst_rows = dst_stride == 0 ? 0 : dst.data[p].size() / dst_stride;
        const std::size_t bytes = std::min(stride, dst_stride);
        for (std::size_t y = 0; y < rows && y < dst_rows; ++y) {
            std::memcpy(dst.data[p].data() + y * dst_stride, base + y * stride, bytes);
        }
    }
    CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
    dst.pts = src.pts;
    dst.pkt_dts = src.pkt_dts;
    dst.duration = src.duration;
    dst.time_base = src.time_base;
    dst.key_frame = src.key_frame;
    dst.sample_aspect_ratio = src.sample_aspect_ratio;
    return 0;
}

#else

std::uint32_t map_videotoolbox_format_from_pixfmt(PixelFormat) {
    return 0;
}

PixelFormat map_videotoolbox_format_to_pixfmt(std::uint32_t) {
    return PixelFormat::NONE;
}

int videotoolbox_device_create() {
    return ERROR_ENOSYS;
}

int videotoolbox_transfer_get_formats(const Frame &, std::vector<PixelFormat> &) {
    return ERROR_ENOSYS;
}

int videotoolbox_transfer_data_from(Frame &, const Frame &) {
    return ERROR_ENOSYS;
}

#endif

}
