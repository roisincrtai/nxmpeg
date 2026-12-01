#include "decoders/h264/h264_dec.hpp"

#include "libnxcodec/codec_internal.hpp"
#include "libnxcodec/videotoolbox.hpp"
#include "libnxutil/hwcontext.hpp"

#include <algorithm>
#include <cstring>
#include <map>

namespace nx {

namespace {

constexpr std::size_t kMaxUnconfirmedPackets = 300;

struct NalUnit {
    const std::uint8_t *data = nullptr;
    std::size_t size = 0;
};

std::vector<NalUnit> split_nal_units(const std::uint8_t *data, std::size_t size, int length_size) {
    std::vector<NalUnit> units;
    if (length_size > 0) {
        std::size_t at = 0;
        while (at + static_cast<std::size_t>(length_size) <= size) {
            std::size_t len = 0;
            for (int i = 0; i < length_size; ++i) {
                len = (len << 8) | data[at + static_cast<std::size_t>(i)];
            }
            at += static_cast<std::size_t>(length_size);
            if (len == 0 || at + len > size) {
                break;
            }
            units.push_back({data + at, len});
            at += len;
        }
        return units;
    }
    std::size_t at = 0;
    std::size_t begin = SIZE_MAX;
    while (at + 3 <= size) {
        if (data[at] == 0 && data[at + 1] == 0 && data[at + 2] == 1) {
            if (begin != SIZE_MAX) {
                std::size_t end = at;
                while (end > begin && data[end - 1] == 0) {
                    --end;
                }
                if (end > begin) {
                    units.push_back({data + begin, end - begin});
                }
            }
            at += 3;
            begin = at;
        } else {
            ++at;
        }
    }
    if (begin != SIZE_MAX && begin < size) {
        units.push_back({data + begin, size - begin});
    }
    return units;
}

int parameter_set_id(const NalUnit &nal, int type, h264::Sps *sps_out) {
    std::vector<std::uint8_t> rbsp;
    h264::nal_to_rbsp(nal.data + 1, nal.size - 1, rbsp);
    h264::BitReader br(rbsp.data(), rbsp.size());
    if (type == 7) {
        h264::Sps sps;
        if (h264::parse_sps(br, sps) < 0) {
            return -1;
        }
        if (sps_out != nullptr) {
            *sps_out = sps;
        }
        return sps.id;
    }
    const std::uint32_t id = br.ue();
    return br.overrun() || id > 255 ? -1 : static_cast<int>(id);
}

class H264Decoder final : public CodecImpl {
public:
    bool uses_receive_frame() const override { return true; }

    int init(CodecContext &avctx) override {
        avctx.pix_fmt = PixelFormat::YUV420P;
        avctx.sw_pix_fmt = PixelFormat::YUV420P;
        const int r = dec_.decode_extradata(avctx.extradata);
        if (r == ERROR_PATCHWELCOME) {
            return r;
        }
        update_context(avctx);
        if (avctx.hw_device_ctx && avctx.hw_device_ctx->type == HWDeviceType::VIDEOTOOLBOX &&
            VideotoolboxContext::hardware_decode_supported(CodecID::H264)) {
            hw_sw_format_ = avctx.hw_frames_ctx ? avctx.hw_frames_ctx->sw_format : PixelFormat::NV12;
            read_extradata(avctx.extradata);
            hardware_ = true;
            avctx.pix_fmt = PixelFormat::VIDEOTOOLBOX;
        }
        return 0;
    }

    int receive_frame(CodecContext &avctx, Frame &frame) override {
        if (hardware_) {
            const int ret = receive_hardware(avctx, frame);
            if (hardware_) {
                return ret;
            }
        }
        return receive_software(avctx, frame);
    }

    void flush(CodecContext &) override {
        dec_.reset();
        eof_ = false;
        pending_.clear();
        if (hardware_) {
            vt_.flush();
            reorder_.clear();
        }
    }

private:
    int receive_software(CodecContext &avctx, Frame &frame) {
        while (true) {
            if (h264::PicPtr pic = dec_.pop_output()) {
                return emit(avctx, *pic, frame);
            }
            if (eof_) {
                return ERROR_EOF;
            }
            Packet pkt;
            int ret = 0;
            if (!pending_.empty()) {
                pkt = std::move(pending_.front());
                pending_.pop_front();
            } else {
                ret = avctx.get_packet(pkt);
            }
            if (ret == ERROR_EOF) {
                dec_.finish_pending();
                dec_.flush_output();
                eof_ = true;
                continue;
            }
            if (ret < 0) {
                return ret;
            }
            const std::int64_t pts = pkt.pts == NOPTS_VALUE ? h264::NO_PTS : pkt.pts;
            const int r = dec_.decode_packet(pkt.data.data(), pkt.data.size(), pts);
            update_context(avctx);
            if (r == ERROR_PATCHWELCOME) {
                return r;
            }
        }
    }

    int receive_hardware(CodecContext &avctx, Frame &frame) {
        while (true) {
            if (!reorder_.empty() && (eof_ || static_cast<int>(reorder_.size()) > reorder_depth_)) {
                auto earliest = std::min_element(reorder_.begin(), reorder_.end(),
                                                 [](const Frame &a, const Frame &b) { return a.pts < b.pts; });
                frame = std::move(*earliest);
                reorder_.erase(earliest);
                return 0;
            }
            if (eof_) {
                return ERROR_EOF;
            }
            Packet pkt;
            const int ret = avctx.get_packet(pkt);
            if (ret == ERROR_EOF) {
                vt_.wait();
                collect(avctx);
                eof_ = true;
                continue;
            }
            if (ret < 0) {
                return ret;
            }
            if (!confirmed_) {
                replay_.push_back(pkt);
            }
            const int r = decode_hardware(avctx, pkt);
            if (r < 0 || (!confirmed_ && replay_.size() > kMaxUnconfirmedPackets)) {
                fall_back(avctx, pkt);
                return ERROR_EAGAIN;
            }
        }
    }

    int decode_hardware(CodecContext &avctx, const Packet &pkt) {
        bool changed = false;
        sample_.clear();
        for (const NalUnit &nal : split_nal_units(pkt.data.data(), pkt.data.size(), nal_length_size_)) {
            const int type = nal.data[0] & 0x1f;
            if (type == 7 || type == 8) {
                changed |= store_parameter_set(nal, type);
                continue;
            }
            if (type == 9 || type == 12) {
                continue;
            }
            const std::uint32_t len = static_cast<std::uint32_t>(nal.size);
            const std::uint8_t prefix[4] = {static_cast<std::uint8_t>(len >> 24), static_cast<std::uint8_t>(len >> 16),
                                            static_cast<std::uint8_t>(len >> 8), static_cast<std::uint8_t>(len)};
            sample_.insert(sample_.end(), prefix, prefix + 4);
            sample_.insert(sample_.end(), nal.data, nal.data + nal.size);
        }
        if ((changed || !vt_.valid()) && !sps_.empty() && !pps_.empty()) {
            if (vt_.valid()) {
                vt_.wait();
                collect(avctx);
            }
            const int r = start_session(avctx);
            if (r < 0) {
                return r;
            }
        }
        if (!vt_.valid() || sample_.empty()) {
            return 0;
        }
        const std::int64_t pts = pkt.pts != NOPTS_VALUE ? pkt.pts : pkt.dts;
        const int r = vt_.decode(sample_.data(), sample_.size(), pts);
        const std::size_t before = reorder_.size();
        collect(avctx);
        if (r < 0) {
            return confirmed_ ? 0 : r;
        }
        if (reorder_.size() > before && !confirmed_) {
            confirmed_ = true;
            replay_.clear();
        }
        return 0;
    }

    int start_session(CodecContext &avctx) {
        std::vector<std::vector<std::uint8_t>> sps;
        std::vector<std::vector<std::uint8_t>> pps;
        int depth = 0;
        for (const auto &[id, nal] : sps_) {
            sps.push_back(nal.bytes);
            const h264::Sps &info = nal.sps;
            if (info.poc_type == 2) {
                continue;
            }
            depth = std::max(depth, info.bitstream_restriction ? info.num_reorder_frames : h264::max_dpb_frames(info));
        }
        for (const auto &[id, nal] : pps_) {
            pps.push_back(nal.bytes);
        }
        const int r = vt_.init_h264(sps, pps, hw_sw_format_);
        if (r < 0) {
            return r;
        }
        reorder_depth_ = depth;
        avctx.width = vt_.width();
        avctx.height = vt_.height();
        return 0;
    }

    bool store_parameter_set(const NalUnit &nal, int type) {
        ParameterSet set;
        const int id = parameter_set_id(nal, type, type == 7 ? &set.sps : nullptr);
        if (id < 0) {
            return false;
        }
        set.bytes.assign(nal.data, nal.data + nal.size);
        auto &table = type == 7 ? sps_ : pps_;
        auto found = table.find(id);
        if (found != table.end() && found->second.bytes == set.bytes) {
            return false;
        }
        table[id] = std::move(set);
        return true;
    }

    void read_extradata(const std::vector<std::uint8_t> &extra) {
        if (extra.empty()) {
            return;
        }
        if (extra[0] != 1) {
            for (const NalUnit &nal : split_nal_units(extra.data(), extra.size(), 0)) {
                const int type = nal.data[0] & 0x1f;
                if (type == 7 || type == 8) {
                    store_parameter_set(nal, type);
                }
            }
            return;
        }
        if (extra.size() < 7) {
            return;
        }
        nal_length_size_ = (extra[4] & 3) + 1;
        std::size_t at = 5;
        for (int pass = 0; pass < 2 && at < extra.size(); ++pass) {
            const int count = pass == 0 ? (extra[at] & 0x1f) : extra[at];
            ++at;
            for (int i = 0; i < count && at + 2 <= extra.size(); ++i) {
                const std::size_t len = (static_cast<std::size_t>(extra[at]) << 8) | extra[at + 1];
                at += 2;
                if (len == 0 || at + len > extra.size()) {
                    return;
                }
                store_parameter_set({extra.data() + at, len}, pass == 0 ? 7 : 8);
                at += len;
            }
        }
    }

    void collect(CodecContext &avctx) {
        Frame out;
        while (vt_.receive(out)) {
            out.time_base = avctx.pkt_timebase;
            out.hw_frames_ctx = avctx.hw_frames_ctx;
            if (dec_.sar_num() > 0 && dec_.sar_den() > 0) {
                out.sample_aspect_ratio = Rational{dec_.sar_num(), dec_.sar_den()};
            }
            reorder_.push_back(std::move(out));
            out = Frame{};
        }
    }

    void fall_back(CodecContext &avctx, const Packet &current) {
        hardware_ = false;
        vt_.close();
        reorder_.clear();
        if (confirmed_) {
            pending_.push_back(current);
        } else {
            pending_.assign(replay_.begin(), replay_.end());
        }
        replay_.clear();
        avctx.pix_fmt = PixelFormat::YUV420P;
    }

    void update_context(CodecContext &avctx) {
        if (dec_.has_size()) {
            avctx.width = dec_.width();
            avctx.height = dec_.height();
            avctx.pix_fmt = hardware_ ? PixelFormat::VIDEOTOOLBOX : PixelFormat::YUV420P;
            if (dec_.sar_num() > 0 && dec_.sar_den() > 0) {
                avctx.sample_aspect_ratio = Rational{dec_.sar_num(), dec_.sar_den()};
            }
        }
    }

    int emit(CodecContext &avctx, const h264::Picture &pic, Frame &frame) {
        const int width = pic.width - pic.crop_left - pic.crop_right;
        const int height = pic.height - pic.crop_top - pic.crop_bottom;
        frame.width = width;
        frame.height = height;
        frame.format = static_cast<int>(PixelFormat::YUV420P);
        const int ret = frame.get_buffer();
        if (ret < 0) {
            return ret;
        }
        for (int c = 0; c < 3; ++c) {
            const int sx = c == 0 ? pic.crop_left : pic.crop_left / 2;
            const int sy = c == 0 ? pic.crop_top : pic.crop_top / 2;
            const int w = c == 0 ? width : (width + 1) / 2;
            const int h = c == 0 ? height : (height + 1) / 2;
            const int src_stride = pic.stride[c];
            const int dst_stride = frame.linesize[static_cast<std::size_t>(c)];
            const std::uint8_t *src = pic.plane[c].data() + static_cast<std::ptrdiff_t>(sy) * src_stride + sx;
            std::uint8_t *dst = frame.data[static_cast<std::size_t>(c)].data();
            for (int y = 0; y < h; ++y) {
                std::memcpy(dst + static_cast<std::ptrdiff_t>(y) * dst_stride, src + static_cast<std::ptrdiff_t>(y) * src_stride,
                            static_cast<std::size_t>(w));
            }
        }
        frame.key_frame = pic.idr;
        frame.pts = pic.pts == h264::NO_PTS ? NOPTS_VALUE : pic.pts;
        frame.time_base = avctx.pkt_timebase;
        if (pic.sar_num > 0 && pic.sar_den > 0) {
            frame.sample_aspect_ratio = Rational{pic.sar_num, pic.sar_den};
        }
        return 0;
    }

    struct ParameterSet {
        std::vector<std::uint8_t> bytes;
        h264::Sps sps;
    };

    h264::Decoder dec_;
    bool eof_ = false;
    std::deque<Packet> pending_;

    bool hardware_ = false;
    bool confirmed_ = false;
    PixelFormat hw_sw_format_ = PixelFormat::NV12;
    VideotoolboxContext vt_;
    int nal_length_size_ = 0;
    std::map<int, ParameterSet> sps_;
    std::map<int, ParameterSet> pps_;
    std::vector<std::uint8_t> sample_;
    std::vector<Packet> replay_;
    std::vector<Frame> reorder_;
    int reorder_depth_ = 0;
};

const CodecRegistrar registrar{Codec{"h264", "H.264 Advanced Video Coding", MediaType::VIDEO, CodecID::H264,
                                     CODEC_CAP_DELAY, [] { return std::make_unique<H264Decoder>(); },
                                     {CodecHWConfig{PixelFormat::VIDEOTOOLBOX,
                                                    CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX | CODEC_HW_CONFIG_METHOD_HW_FRAMES_CTX,
                                                    HWDeviceType::VIDEOTOOLBOX}}}};

}

}
