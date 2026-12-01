#include "libnxcodec/videotoolbox.hpp"

#include "libnxutil/error.hpp"
#include "libnxutil/hwcontext_videotoolbox.hpp"

#if defined(__APPLE__)
#include <CoreMedia/CoreMedia.h>
#include <VideoToolbox/VideoToolbox.h>
#endif

namespace nx {

#if defined(__APPLE__)

namespace {

class CFHolder {
public:
    explicit CFHolder(CFTypeRef ref = nullptr) : ref_(ref) {}
    ~CFHolder() {
        if (ref_ != nullptr) {
            CFRelease(ref_);
        }
    }
    CFHolder(const CFHolder &) = delete;
    CFHolder &operator=(const CFHolder &) = delete;
    CFTypeRef get() const { return ref_; }

private:
    CFTypeRef ref_;
};

CFMutableDictionaryRef new_dictionary() {
    return CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

}

struct VideotoolboxContext::Session {
    CMVideoFormatDescriptionRef format = nullptr;
    VTDecompressionSessionRef session = nullptr;

    ~Session() {
        if (session != nullptr) {
            VTDecompressionSessionWaitForAsynchronousFrames(session);
            VTDecompressionSessionInvalidate(session);
            CFRelease(session);
        }
        if (format != nullptr) {
            CFRelease(format);
        }
    }
};

VideotoolboxContext::VideotoolboxContext() = default;

VideotoolboxContext::~VideotoolboxContext() {
    close();
}

bool VideotoolboxContext::hardware_decode_supported(CodecID id) {
    switch (id) {
    case CodecID::H264:
        return VTIsHardwareDecodeSupported(kCMVideoCodecType_H264);
    default:
        return false;
    }
}

int VideotoolboxContext::init_h264(const std::vector<std::vector<std::uint8_t>> &sps,
                                   const std::vector<std::vector<std::uint8_t>> &pps, PixelFormat sw_format) {
    close();
    if (sps.empty() || pps.empty()) {
        return ERROR_INVALIDDATA;
    }
    std::vector<const std::uint8_t *> pointers;
    std::vector<std::size_t> sizes;
    for (const auto &list : {&sps, &pps}) {
        for (const auto &nal : *list) {
            pointers.push_back(nal.data());
            sizes.push_back(nal.size());
        }
    }
    auto session = std::make_unique<Session>();
    OSStatus status = CMVideoFormatDescriptionCreateFromH264ParameterSets(kCFAllocatorDefault, pointers.size(), pointers.data(),
                                                                          sizes.data(), 4, &session->format);
    if (status != noErr) {
        return ERROR_INVALIDDATA;
    }
    const CMVideoDimensions dims = CMVideoFormatDescriptionGetDimensions(session->format);
    width_ = dims.width;
    height_ = dims.height;

    CFHolder specification(new_dictionary());
    auto *spec = static_cast<CFMutableDictionaryRef>(const_cast<void *>(specification.get()));
    CFDictionarySetValue(spec, kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder, kCFBooleanTrue);
    CFDictionarySetValue(spec, kVTVideoDecoderSpecification_RequireHardwareAcceleratedVideoDecoder, kCFBooleanTrue);

    std::uint32_t cv_format = map_videotoolbox_format_from_pixfmt(sw_format);
    if (cv_format == 0) {
        cv_format = map_videotoolbox_format_from_pixfmt(PixelFormat::NV12);
    }
    const std::int32_t cv_format_signed = static_cast<std::int32_t>(cv_format);
    CFHolder format_number(CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &cv_format_signed));
    CFHolder surface_properties(new_dictionary());
    CFHolder attributes(new_dictionary());
    auto *attrs = static_cast<CFMutableDictionaryRef>(const_cast<void *>(attributes.get()));
    CFDictionarySetValue(attrs, kCVPixelBufferPixelFormatTypeKey, format_number.get());
    CFDictionarySetValue(attrs, kCVPixelBufferIOSurfacePropertiesKey, surface_properties.get());
    CFDictionarySetValue(attrs, kCVPixelBufferMetalCompatibilityKey, kCFBooleanTrue);

    VTDecompressionOutputCallbackRecord callback;
    callback.decompressionOutputRefCon = this;
    callback.decompressionOutputCallback = [](void *refcon, void *, OSStatus result, VTDecodeInfoFlags, CVImageBufferRef image,
                                              CMTime pts, CMTime) {
        const bool has_pts = (pts.flags & kCMTimeFlags_Valid) != 0;
        static_cast<VideotoolboxContext *>(refcon)->output(static_cast<int>(result), image, has_pts ? pts.value : 0, has_pts);
    };
    status = VTDecompressionSessionCreate(kCFAllocatorDefault, session->format, spec, attrs, &callback, &session->session);
    if (status != noErr) {
        return ERROR_EXTERNAL;
    }
    session_ = std::move(session);
    last_status_ = 0;
    return 0;
}

void VideotoolboxContext::output(int status, void *image, std::int64_t pts, bool has_pts) {
    std::lock_guard lock(mutex_);
    if (status != noErr || image == nullptr) {
        if (status != noErr) {
            last_status_ = status;
        }
        return;
    }
    auto *buffer = static_cast<CVPixelBufferRef>(image);
    Frame frame;
    frame.format = static_cast<int>(PixelFormat::VIDEOTOOLBOX);
    frame.width = static_cast<int>(CVPixelBufferGetWidth(buffer));
    frame.height = static_cast<int>(CVPixelBufferGetHeight(buffer));
    frame.pts = has_pts ? pts : NOPTS_VALUE;
    frame.hw_surface = videotoolbox_retain_pixel_buffer(buffer);
    frames_.push_back(std::move(frame));
}

int VideotoolboxContext::decode(const std::uint8_t *sample, std::size_t size, std::int64_t pts) {
    if (!session_) {
        return ERROR_EINVAL;
    }
    CMBlockBufferRef block = nullptr;
    OSStatus status = CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, nullptr, size, kCFAllocatorDefault, nullptr, 0, size,
                                                         kCMBlockBufferAssureMemoryNowFlag, &block);
    if (status != noErr) {
        return ERROR_ENOMEM;
    }
    CFHolder block_holder(block);
    if (CMBlockBufferReplaceDataBytes(sample, block, 0, size) != noErr) {
        return ERROR_ENOMEM;
    }
    CMSampleTimingInfo timing;
    timing.duration = kCMTimeInvalid;
    timing.decodeTimeStamp = kCMTimeInvalid;
    timing.presentationTimeStamp = pts == NOPTS_VALUE ? kCMTimeInvalid : CMTimeMake(pts, 1);
    const std::size_t sample_size = size;
    CMSampleBufferRef sample_buffer = nullptr;
    status = CMSampleBufferCreateReady(kCFAllocatorDefault, block, session_->format, 1, 1, &timing, 1, &sample_size, &sample_buffer);
    if (status != noErr) {
        return ERROR_ENOMEM;
    }
    CFHolder sample_holder(sample_buffer);
    {
        std::lock_guard lock(mutex_);
        last_status_ = 0;
    }
    VTDecodeInfoFlags info = 0;
    status = VTDecompressionSessionDecodeFrame(session_->session, sample_buffer, 0, nullptr, &info);
    if (status != noErr) {
        return ERROR_EXTERNAL;
    }
    std::lock_guard lock(mutex_);
    return last_status_ != 0 ? ERROR_EXTERNAL : 0;
}

void VideotoolboxContext::wait() {
    if (session_) {
        VTDecompressionSessionWaitForAsynchronousFrames(session_->session);
    }
}

bool VideotoolboxContext::receive(Frame &frame) {
    std::lock_guard lock(mutex_);
    if (frames_.empty()) {
        return false;
    }
    frame = std::move(frames_.front());
    frames_.pop_front();
    return true;
}

void VideotoolboxContext::flush() {
    wait();
    std::lock_guard lock(mutex_);
    frames_.clear();
    last_status_ = 0;
}

void VideotoolboxContext::close() {
    session_.reset();
    std::lock_guard lock(mutex_);
    frames_.clear();
    last_status_ = 0;
}

bool VideotoolboxContext::valid() const {
    return session_ != nullptr;
}

#else

struct VideotoolboxContext::Session {};

VideotoolboxContext::VideotoolboxContext() = default;
VideotoolboxContext::~VideotoolboxContext() = default;

bool VideotoolboxContext::hardware_decode_supported(CodecID) {
    return false;
}

int VideotoolboxContext::init_h264(const std::vector<std::vector<std::uint8_t>> &, const std::vector<std::vector<std::uint8_t>> &,
                                   PixelFormat) {
    return ERROR_ENOSYS;
}

int VideotoolboxContext::decode(const std::uint8_t *, std::size_t, std::int64_t) {
    return ERROR_ENOSYS;
}

void VideotoolboxContext::output(int, void *, std::int64_t, bool) {}
void VideotoolboxContext::wait() {}
bool VideotoolboxContext::receive(Frame &) {
    return false;
}
void VideotoolboxContext::flush() {}
void VideotoolboxContext::close() {}
bool VideotoolboxContext::valid() const {
    return false;
}

#endif

}
