#include "libnxdevice/nxdevice.hpp"
#include "libnxutil/error.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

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

class NullAudioOutput final : public DeviceImpl {
public:
    ~NullAudioOutput() override { close(); }

    int open(const DeviceParameters &parameters) override {
        rate_ = parameters.sample_rate > 0 ? parameters.sample_rate : 48000;
        channels_ = parameters.ch_layout.nb_channels > 0 ? parameters.ch_layout.nb_channels : 2;
        buffer_ = parameters.buffer_size > 0 ? parameters.buffer_size : 512;
        render_ = parameters.render;
        if (render_) {
            samples_.assign(static_cast<std::size_t>(buffer_) * static_cast<std::size_t>(channels_), 0.0f);
            return start();
        }
        return 0;
    }

    int write_frame(const Frame &frame) override {
        frames_.fetch_add(frame.nb_samples);
        return 0;
    }

    int start() override {
        if (!render_ || running_.load()) {
            return 0;
        }
        running_.store(true);
        worker_ = std::thread([this] { pump(); });
        return 0;
    }

    int stop() override {
        if (!running_.exchange(false)) {
            return 0;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        return 0;
    }

    void close() override { stop(); }

    DeviceStatus status() const override {
        DeviceStatus out;
        out.running = running_.load();
        out.endpoint = "null";
        out.sample_rate = rate_;
        out.channels = channels_;
        out.buffer_size = buffer_;
        out.latency = static_cast<double>(buffer_) / rate_;
        out.frames = frames_.load();
        return out;
    }

private:
    void pump() {
        const auto period = std::chrono::duration<double>(static_cast<double>(buffer_) / rate_);
        auto next = std::chrono::steady_clock::now();
        while (running_.load()) {
            render_(samples_.data(), buffer_, channels_);
            frames_.fetch_add(buffer_);
            next += std::chrono::duration_cast<std::chrono::steady_clock::duration>(period);
            std::this_thread::sleep_until(next);
        }
    }

    int rate_ = 48000;
    int channels_ = 2;
    int buffer_ = 512;
    AudioRenderCallback render_;
    std::vector<float> samples_;
    std::thread worker_;
    std::atomic<bool> running_{false};
    std::atomic<std::int64_t> frames_{0};
};

const DeviceRegistrar null_video{Device{"null", "Null video output", MediaType::VIDEO, DeviceDirection::OUTPUT,
                                        [] { return std::make_unique<NullOutput>(); }}};
const DeviceRegistrar null_audio{Device{"anull", "Null audio output", MediaType::AUDIO, DeviceDirection::OUTPUT,
                                        [] { return std::make_unique<NullAudioOutput>(); }}};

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

int DeviceContext::start() {
    return priv_->start();
}

int DeviceContext::stop() {
    return priv_->stop();
}

DeviceStatus DeviceContext::status() const {
    return priv_->status();
}

}
