#pragma once

#include "libnxutil/frame.hpp"
#include "libnxutil/pixfmt.hpp"

#include <memory>
#include <string_view>
#include <vector>

namespace nx {

enum class HWDeviceType {
    NONE,
    VIDEOTOOLBOX,
};

struct HWDeviceContext {
    HWDeviceType type = HWDeviceType::NONE;
};

struct HWFramesContext {
    std::shared_ptr<HWDeviceContext> device_ref;
    PixelFormat format = PixelFormat::NONE;
    PixelFormat sw_format = PixelFormat::NONE;
    int width = 0;
    int height = 0;
};

HWDeviceType hwdevice_find_type_by_name(std::string_view name);
std::string_view hwdevice_get_type_name(HWDeviceType type);
HWDeviceType hwdevice_iterate_types(HWDeviceType previous);
int hwdevice_ctx_create(std::shared_ptr<HWDeviceContext> &device, HWDeviceType type);
std::shared_ptr<HWFramesContext> hwframe_ctx_alloc(const std::shared_ptr<HWDeviceContext> &device);
int hwframe_transfer_get_formats(const Frame &frame, std::vector<PixelFormat> &formats);
int hwframe_transfer_data(Frame &dst, const Frame &src);

}
