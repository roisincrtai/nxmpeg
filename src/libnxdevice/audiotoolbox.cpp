#include "libnxdevice/nxdevice.hpp"

#if defined(__APPLE__)

#include "libnxutil/error.hpp"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

namespace nx {

namespace {

float sample_at(const Frame &frame, SampleFormat format, int channel, int index) {
    const int channels = frame.ch_layout.nb_channels;
    const int bytes = get_bytes_per_sample(format);
    const bool planar = sample_fmt_is_planar(format);
    const std::size_t plane = planar ? static_cast<std::size_t>(channel) : 0;
    const std::size_t offset = planar ? static_cast<std::size_t>(index) * static_cast<std::size_t>(bytes)
                                      : (static_cast<std::size_t>(index) * static_cast<std::size_t>(channels) +
                                         static_cast<std::size_t>(channel)) *
                                            static_cast<std::size_t>(bytes);
    if (plane >= frame.data.size() || offset + static_cast<std::size_t>(bytes) > frame.data[plane].size()) {
        return 0.0f;
    }
    const std::uint8_t *p = frame.data[plane].data() + offset;
    switch (format) {
    case SampleFormat::U8:
    case SampleFormat::U8P:
        return (static_cast<float>(p[0]) - 128.0f) / 128.0f;
    case SampleFormat::S16:
    case SampleFormat::S16P: {
        std::int16_t v = 0;
        std::memcpy(&v, p, 2);
        return static_cast<float>(v) / 32768.0f;
    }
    case SampleFormat::S32:
    case SampleFormat::S32P: {
        std::int32_t v = 0;
        std::memcpy(&v, p, 4);
        return static_cast<float>(static_cast<double>(v) / 2147483648.0);
    }
    case SampleFormat::FLT:
    case SampleFormat::FLTP: {
        float v = 0.0f;
        std::memcpy(&v, p, 4);
        return v;
    }
    case SampleFormat::DBL:
    case SampleFormat::DBLP: {
        double v = 0.0;
        std::memcpy(&v, p, 8);
        return static_cast<float>(v);
    }
    case SampleFormat::NONE:
        break;
    }
    return 0.0f;
}

template <typename Value>
Value property(AudioObjectID object, AudioObjectPropertySelector selector, AudioObjectPropertyScope scope, Value fallback) {
    AudioObjectPropertyAddress address{selector, scope, kAudioObjectPropertyElementMain};
    Value value = fallback;
    UInt32 size = sizeof(Value);
    if (AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, &value) != noErr) {
        return fallback;
    }
    return value;
}

AudioDeviceID default_output_device() {
    return property<AudioDeviceID>(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice,
                                   kAudioObjectPropertyScopeGlobal, kAudioObjectUnknown);
}

std::string device_name(AudioDeviceID device) {
    if (device == kAudioObjectUnknown) {
        return {};
    }
    AudioObjectPropertyAddress address{kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
                                       kAudioObjectPropertyElementMain};
    CFStringRef name = nullptr;
    UInt32 size = sizeof(name);
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, &name) != noErr || name == nullptr) {
        return {};
    }
    const CFIndex length = CFStringGetMaximumSizeForEncoding(CFStringGetLength(name), kCFStringEncodingUTF8) + 1;
    std::vector<char> text(static_cast<std::size_t>(length), '\0');
    std::string out;
    if (CFStringGetCString(name, text.data(), length, kCFStringEncodingUTF8)) {
        out = text.data();
    }
    CFRelease(name);
    return out;
}

std::uint32_t stream_latency(AudioDeviceID device) {
    AudioObjectPropertyAddress address{kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput,
                                       kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &address, 0, nullptr, &size) != noErr || size < sizeof(AudioStreamID)) {
        return 0;
    }
    std::vector<AudioStreamID> streams(size / sizeof(AudioStreamID));
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, streams.data()) != noErr) {
        return 0;
    }
    return property<UInt32>(streams[0], kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal, 0);
}

class AudioToolboxOutput final : public DeviceImpl {
public:
    ~AudioToolboxOutput() override { close(); }

    int open(const DeviceParameters &parameters) override {
        const AudioDeviceID device = default_output_device();
        if (device == kAudioObjectUnknown) {
            return ERROR_IO;
        }
        const double hardware_rate = property<Float64>(device, kAudioDevicePropertyNominalSampleRate,
                                                       kAudioObjectPropertyScopeGlobal, 48000.0);
        rate_ = parameters.sample_rate > 0 ? parameters.sample_rate : static_cast<int>(hardware_rate);
        channels_ = parameters.ch_layout.nb_channels > 0 ? parameters.ch_layout.nb_channels : 2;
        if (rate_ < 8000 || rate_ > 384000 || channels_ > 8) {
            return ERROR_EINVAL;
        }
        render_ = parameters.render;

        AudioComponentDescription description{};
        description.componentType = kAudioUnitType_Output;
        description.componentSubType = kAudioUnitSubType_DefaultOutput;
        description.componentManufacturer = kAudioUnitManufacturer_Apple;
        AudioComponent component = AudioComponentFindNext(nullptr, &description);
        if (component == nullptr || AudioComponentInstanceNew(component, &unit_) != noErr) {
            unit_ = nullptr;
            return ERROR_EXTERNAL;
        }

        AudioStreamBasicDescription format{};
        format.mSampleRate = static_cast<Float64>(rate_);
        format.mFormatID = kAudioFormatLinearPCM;
        format.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        format.mChannelsPerFrame = static_cast<UInt32>(channels_);
        format.mBitsPerChannel = 32;
        format.mFramesPerPacket = 1;
        format.mBytesPerFrame = static_cast<UInt32>(channels_) * 4;
        format.mBytesPerPacket = format.mBytesPerFrame;
        if (AudioUnitSetProperty(unit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &format,
                                 sizeof(format)) != noErr) {
            close();
            return ERROR_EXTERNAL;
        }
        if (parameters.buffer_size > 0) {
            const UInt32 frames = static_cast<UInt32>(parameters.buffer_size);
            AudioUnitSetProperty(unit_, kAudioDevicePropertyBufferFrameSize, kAudioUnitScope_Global, 0, &frames,
                                 sizeof(frames));
        }
        AURenderCallbackStruct callback{};
        callback.inputProc = &AudioToolboxOutput::render_proc;
        callback.inputProcRefCon = this;
        if (AudioUnitSetProperty(unit_, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &callback,
                                 sizeof(callback)) != noErr) {
            close();
            return ERROR_EXTERNAL;
        }
        if (AudioUnitInitialize(unit_) != noErr) {
            close();
            return ERROR_EXTERNAL;
        }
        initialized_ = true;
        if (!render_) {
            ring_.assign(static_cast<std::size_t>(std::max(rate_ / 4, 4096)) * static_cast<std::size_t>(channels_), 0.0f);
        }
        return start();
    }

    int start() override {
        if (unit_ == nullptr) {
            return ERROR_EINVAL;
        }
        if (running_.load()) {
            return 0;
        }
        if (AudioOutputUnitStart(unit_) != noErr) {
            return ERROR_EXTERNAL;
        }
        running_.store(true);
        return 0;
    }

    int stop() override {
        if (unit_ == nullptr) {
            return ERROR_EINVAL;
        }
        if (!running_.load()) {
            return 0;
        }
        if (AudioOutputUnitStop(unit_) != noErr) {
            return ERROR_EXTERNAL;
        }
        running_.store(false);
        return 0;
    }

    int write_frame(const Frame &frame) override {
        if (unit_ == nullptr || render_) {
            return ERROR_EINVAL;
        }
        const auto format = static_cast<SampleFormat>(frame.format);
        if (format == SampleFormat::NONE || frame.ch_layout.nb_channels <= 0) {
            return ERROR_EINVAL;
        }
        const std::size_t capacity_frames = ring_.size() / static_cast<std::size_t>(channels_);
        int written = 0;
        while (written < frame.nb_samples) {
            const std::uint64_t head = head_.load(std::memory_order_relaxed);
            const std::uint64_t tail = tail_.load(std::memory_order_acquire);
            const std::uint64_t space = capacity_frames - (head - tail);
            if (space == 0) {
                if (!running_.load()) {
                    return ERROR_EAGAIN;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            const int count = static_cast<int>(std::min<std::uint64_t>(space, static_cast<std::uint64_t>(frame.nb_samples - written)));
            for (int i = 0; i < count; ++i) {
                const std::size_t slot = static_cast<std::size_t>((head + static_cast<std::uint64_t>(i)) % capacity_frames) *
                                         static_cast<std::size_t>(channels_);
                for (int c = 0; c < channels_; ++c) {
                    const int source = std::min(c, frame.ch_layout.nb_channels - 1);
                    ring_[slot + static_cast<std::size_t>(c)] = sample_at(frame, format, source, written + i);
                }
            }
            head_.store(head + static_cast<std::uint64_t>(count), std::memory_order_release);
            written += count;
            fed_.store(true);
        }
        return 0;
    }

    void close() override {
        if (unit_ != nullptr) {
            if (running_.load()) {
                AudioOutputUnitStop(unit_);
                running_.store(false);
            }
            if (initialized_) {
                AudioUnitUninitialize(unit_);
                initialized_ = false;
            }
            AudioComponentInstanceDispose(unit_);
            unit_ = nullptr;
        }
    }

    DeviceStatus status() const override {
        DeviceStatus out;
        out.running = running_.load();
        out.sample_rate = rate_;
        out.channels = channels_;
        out.frames = frames_.load();
        out.underruns = underruns_.load();
        const AudioDeviceID device = default_output_device();
        out.endpoint = device_name(device);
        UInt32 buffer = 0;
        UInt32 size = sizeof(buffer);
        if (unit_ != nullptr &&
            AudioUnitGetProperty(unit_, kAudioDevicePropertyBufferFrameSize, kAudioUnitScope_Global, 0, &buffer, &size) == noErr) {
            out.buffer_size = static_cast<int>(buffer);
        }
        const UInt32 device_latency =
            property<UInt32>(device, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput, 0) +
            property<UInt32>(device, kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeOutput, 0) +
            stream_latency(device);
        const double hardware_rate = property<Float64>(device, kAudioDevicePropertyNominalSampleRate,
                                                       kAudioObjectPropertyScopeGlobal, static_cast<Float64>(rate_));
        double unit_latency = 0.0;
        size = sizeof(unit_latency);
        if (unit_ != nullptr) {
            AudioUnitGetProperty(unit_, kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0, &unit_latency, &size);
        }
        out.latency = (static_cast<double>(device_latency) + static_cast<double>(out.buffer_size)) / std::max(hardware_rate, 1.0) +
                      unit_latency;
        if (!render_ && rate_ > 0) {
            out.latency += static_cast<double>(head_.load() - tail_.load()) / rate_;
        }
        return out;
    }

private:
    static OSStatus render_proc(void *context, AudioUnitRenderActionFlags *, const AudioTimeStamp *, UInt32, UInt32 frames,
                                AudioBufferList *buffers) {
        auto *self = static_cast<AudioToolboxOutput *>(context);
        self->fill(frames, buffers);
        return noErr;
    }

    void fill(UInt32 frames, AudioBufferList *buffers) {
        if (buffers == nullptr || buffers->mNumberBuffers == 0) {
            return;
        }
        AudioBuffer &buffer = buffers->mBuffers[0];
        auto *out = static_cast<float *>(buffer.mData);
        const std::size_t total = static_cast<std::size_t>(frames) * static_cast<std::size_t>(channels_);
        if (out == nullptr || buffer.mDataByteSize < total * sizeof(float)) {
            return;
        }
        if (render_) {
            render_(out, static_cast<int>(frames), channels_);
        } else {
            const std::size_t capacity_frames = ring_.size() / static_cast<std::size_t>(channels_);
            const std::uint64_t tail = tail_.load(std::memory_order_relaxed);
            const std::uint64_t head = head_.load(std::memory_order_acquire);
            const std::uint64_t available = head - tail;
            const std::uint64_t count = std::min<std::uint64_t>(available, frames);
            for (std::uint64_t i = 0; i < count; ++i) {
                const std::size_t slot = static_cast<std::size_t>((tail + i) % capacity_frames) * static_cast<std::size_t>(channels_);
                std::memcpy(out + i * static_cast<std::uint64_t>(channels_), ring_.data() + slot,
                            static_cast<std::size_t>(channels_) * sizeof(float));
            }
            std::fill(out + count * static_cast<std::uint64_t>(channels_), out + total, 0.0f);
            tail_.store(tail + count, std::memory_order_release);
            if (count < frames && fed_.load()) {
                underruns_.fetch_add(1);
            }
        }
        frames_.fetch_add(static_cast<std::int64_t>(frames));
    }

    AudioComponentInstance unit_ = nullptr;
    bool initialized_ = false;
    int rate_ = 0;
    int channels_ = 2;
    AudioRenderCallback render_;
    std::vector<float> ring_;
    std::atomic<std::uint64_t> head_{0};
    std::atomic<std::uint64_t> tail_{0};
    std::atomic<bool> running_{false};
    std::atomic<bool> fed_{false};
    std::atomic<std::int64_t> frames_{0};
    std::atomic<std::int64_t> underruns_{0};
};

const DeviceRegistrar audiotoolbox_output{Device{"audiotoolbox", "AudioToolbox output device", MediaType::AUDIO,
                                                 DeviceDirection::OUTPUT,
                                                 [] { return std::make_unique<AudioToolboxOutput>(); }}};

}

}

#endif
