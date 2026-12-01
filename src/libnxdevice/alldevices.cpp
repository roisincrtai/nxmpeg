#include "libnxdevice/nxdevice.hpp"
#include "libnxutil/error.hpp"

#include <algorithm>
#include <deque>
#include <mutex>

namespace nx {

namespace {

std::mutex &registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::deque<Device> &registry() {
    static std::deque<Device> devices;
    return devices;
}

class NullOutput final : public DeviceImpl {
public:
    int open(const DeviceParameters &) override { return 0; }
    int write_frame(const Frame &) override { return 0; }
};

const DeviceRegistrar null_video{Device{"null", "Null video output", MediaType::VIDEO, DeviceDirection::OUTPUT,
                                        [] { return std::make_unique<NullOutput>(); }}};
const DeviceRegistrar null_audio{Device{"anull", "Null audio output", MediaType::AUDIO, DeviceDirection::OUTPUT,
                                        [] { return std::make_unique<NullOutput>(); }}};

}

void register_device(Device device) {
    std::lock_guard lock(registry_mutex());
    auto &devices = registry();
    auto same = std::find_if(devices.begin(), devices.end(), [&](const Device &d) { return d.name == device.name; });
    if (same != devices.end()) {
        *same = std::move(device);
    } else {
        devices.push_back(std::move(device));
    }
}

const Device *find_device(const std::string &name) {
    std::lock_guard lock(registry_mutex());
    for (const auto &d : registry()) {
        if (d.name == name) {
            return &d;
        }
    }
    return nullptr;
}

std::vector<const Device *> device_iterate() {
    std::lock_guard lock(registry_mutex());
    std::vector<const Device *> list;
    for (const auto &d : registry()) {
        list.push_back(&d);
    }
    return list;
}

int DeviceContext::open(std::unique_ptr<DeviceContext> &out, const Device *device, const DeviceParameters &parameters) {
    out.reset();
    if (device == nullptr || !device->create) {
        return ERROR_EINVAL;
    }
    std::unique_ptr<DeviceContext> ctx(new DeviceContext());
    ctx->device = device;
    ctx->parameters = parameters;
    ctx->priv_ = device->create();
    const int ret = ctx->priv_->open(parameters);
    if (ret < 0) {
        return ret;
    }
    out = std::move(ctx);
    return 0;
}

DeviceContext::~DeviceContext() {
    if (priv_) {
        priv_->close();
    }
}

int DeviceContext::write_frame(const Frame &frame) {
    return priv_->write_frame(frame);
}

int DeviceContext::read_frame(Frame &frame) {
    return priv_->read_frame(frame);
}

}
