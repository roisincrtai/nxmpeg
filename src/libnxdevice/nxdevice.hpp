#pragma once

#include "libnxutil/channel_layout.hpp"
#include "libnxutil/frame.hpp"
#include "libnxutil/nxutil.hpp"
#include "libnxutil/pixfmt.hpp"
#include "libnxutil/samplefmt.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nx {

enum class DeviceDirection { INPUT, OUTPUT };

using AudioRenderCallback = std::function<void(float *samples, int frames, int channels)>;

struct DeviceParameters {
    MediaType type = MediaType::UNKNOWN;
    int width = 0;
    int height = 0;
    PixelFormat pix_fmt = PixelFormat::NONE;
    int sample_rate = 0;
    SampleFormat sample_fmt = SampleFormat::NONE;
    ChannelLayout ch_layout;
    int buffer_size = 0;
    AudioRenderCallback render;
};

struct DeviceStatus {
    bool running = false;
    std::string endpoint;
    int sample_rate = 0;
    int channels = 0;
    int buffer_size = 0;
    double latency = 0.0;
    std::int64_t frames = 0;
    std::int64_t underruns = 0;
};

class DeviceImpl {
public:
    virtual ~DeviceImpl() = default;

    virtual int open(const DeviceParameters &parameters) = 0;
    virtual int write_frame(const Frame &) { return -1; }
    virtual int read_frame(Frame &) { return -1; }
    virtual void close() {}
    virtual int start() { return 0; }
    virtual int stop() { return 0; }
    virtual DeviceStatus status() const { return {}; }
};

struct Device {
    std::string name;
    std::string long_name;
    MediaType type = MediaType::UNKNOWN;
    DeviceDirection direction = DeviceDirection::OUTPUT;
    std::function<std::unique_ptr<DeviceImpl>()> create;
};

void register_device(Device device);
const Device *find_device(const std::string &name);
std::vector<const Device *> device_iterate();

struct DeviceRegistrar {
    explicit DeviceRegistrar(Device device) { register_device(std::move(device)); }
};

class DeviceContext {
public:
    static int open(std::unique_ptr<DeviceContext> &out, const Device *device, const DeviceParameters &parameters);
    ~DeviceContext();

    int write_frame(const Frame &frame);
    int read_frame(Frame &frame);
    int start();
    int stop();
    DeviceStatus status() const;

    const Device *device = nullptr;
    DeviceParameters parameters;

private:
    DeviceContext() = default;
    std::unique_ptr<DeviceImpl> priv_;
};

}
