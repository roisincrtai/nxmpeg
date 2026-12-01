#include "libnxutil/hwcontext.hpp"

#include "libnxutil/error.hpp"
#include "libnxutil/hwcontext_videotoolbox.hpp"

namespace nx {

namespace {

constexpr HWDeviceType kTypes[] = {HWDeviceType::VIDEOTOOLBOX};

}

HWDeviceType hwdevice_find_type_by_name(std::string_view name) {
    for (HWDeviceType type : kTypes) {
        if (hwdevice_get_type_name(type) == name) {
            return type;
        }
    }
    return HWDeviceType::NONE;
}

std::string_view hwdevice_get_type_name(HWDeviceType type) {
    switch (type) {
    case HWDeviceType::VIDEOTOOLBOX:
        return "videotoolbox";
    case HWDeviceType::NONE:
        break;
    }
    return "none";
}

HWDeviceType hwdevice_iterate_types(HWDeviceType previous) {
    bool take = previous == HWDeviceType::NONE;
    for (HWDeviceType type : kTypes) {
        if (take) {
            return type;
        }
        take = type == previous;
    }
    return HWDeviceType::NONE;
}

int hwdevice_ctx_create(std::shared_ptr<HWDeviceContext> &device, HWDeviceType type) {
    device.reset();
    int ret = ERROR_ENOSYS;
    switch (type) {
    case HWDeviceType::VIDEOTOOLBOX:
        ret = videotoolbox_device_create();
        break;
    case HWDeviceType::NONE:
        ret = ERROR_EINVAL;
        break;
    }
    if (ret < 0) {
        return ret;
    }
    device = std::make_shared<HWDeviceContext>();
    device->type = type;
    return 0;
}

std::shared_ptr<HWFramesContext> hwframe_ctx_alloc(const std::shared_ptr<HWDeviceContext> &device) {
    if (!device) {
        return nullptr;
    }
    auto frames = std::make_shared<HWFramesContext>();
    frames->device_ref = device;
    switch (device->type) {
    case HWDeviceType::VIDEOTOOLBOX:
        frames->format = PixelFormat::VIDEOTOOLBOX;
        frames->sw_format = PixelFormat::NV12;
        break;
    case HWDeviceType::NONE:
        break;
    }
    return frames;
}

int hwframe_transfer_get_formats(const Frame &frame, std::vector<PixelFormat> &formats) {
    formats.clear();
    if (static_cast<PixelFormat>(frame.format) == PixelFormat::VIDEOTOOLBOX) {
        return videotoolbox_transfer_get_formats(frame, formats);
    }
    return ERROR_EINVAL;
}

int hwframe_transfer_data(Frame &dst, const Frame &src) {
    if (static_cast<PixelFormat>(src.format) == PixelFormat::VIDEOTOOLBOX) {
        return videotoolbox_transfer_data_from(dst, src);
    }
    return ERROR_EINVAL;
}

}
