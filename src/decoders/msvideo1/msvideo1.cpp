#include "libnxcodec/codec_internal.hpp"

#include <cstring>

namespace nx {

namespace {

class ByteReader {
public:
    explicit ByteReader(const std::vector<std::uint8_t> &bytes) : bytes_(bytes) {}

    bool left(std::size_t n) const { return at_ + n <= bytes_.size(); }
    std::uint8_t get8() { return bytes_[at_++]; }
    std::uint16_t get16le() {
        const std::uint16_t v = static_cast<std::uint16_t>(bytes_[at_] | (bytes_[at_ + 1] << 8));
        at_ += 2;
        return v;
    }

private:
    const std::vector<std::uint8_t> &bytes_;
    std::size_t at_ = 0;
};

class Msvideo1Decoder final : public CodecImpl {
public:
    int init(CodecContext &avctx) override {
        if (avctx.width <= 0 || avctx.height <= 0 || avctx.width % 4 != 0 || avctx.height % 4 != 0) {
            return ERROR_INVALIDDATA;
        }
        mode_8bit_ = avctx.bits_per_coded_sample == 8;
        avctx.pix_fmt = mode_8bit_ ? PixelFormat::PAL8 : PixelFormat::RGB555LE;
        frame_.width = avctx.width;
        frame_.height = avctx.height;
        frame_.format = static_cast<int>(avctx.pix_fmt);
        const int ret = frame_.get_buffer();
        if (ret < 0) {
            return ret;
        }
        if (mode_8bit_) {
            const auto &extra = avctx.extradata;
            for (int i = 0; i < 256 && static_cast<std::size_t>(i * 4 + 3) < extra.size(); ++i) {
                const std::uint32_t color = 0xff000000u | static_cast<std::uint32_t>(extra[static_cast<std::size_t>(i * 4 + 2)]) << 16 |
                                            static_cast<std::uint32_t>(extra[static_cast<std::size_t>(i * 4 + 1)]) << 8 |
                                            extra[static_cast<std::size_t>(i * 4)];
                std::memcpy(frame_.data[1].data() + i * 4, &color, 4);
            }
        }
        return 0;
    }

    int decode(CodecContext &avctx, Frame &frame, int &got_frame, const Packet &pkt) override {
        got_frame = 0;
        const int ret = mode_8bit_ ? decode_8bit(avctx, pkt.data) : decode_16bit(avctx, pkt.data);
        if (ret < 0) {
            return ret;
        }
        frame = frame_;
        frame.key_frame = (pkt.flags & PKT_FLAG_KEY) != 0;
        frame.pts = pkt.pts;
        frame.duration = pkt.duration;
        got_frame = 1;
        return pkt.size();
    }

private:
    template <typename Block>
    int walk_blocks(CodecContext &avctx, ByteReader &in, Block &&block) {
        const int blocks_wide = avctx.width / 4;
        const int blocks_high = avctx.height / 4;
        int total_blocks = blocks_wide * blocks_high;
        int skip_blocks = 0;
        for (int block_y = blocks_high - 1; block_y >= 0; --block_y) {
            for (int block_x = 0; block_x < blocks_wide; ++block_x) {
                if (skip_blocks > 0) {
                    --skip_blocks;
                    --total_blocks;
                    continue;
                }
                if (!in.left(2)) {
                    return ERROR_INVALIDDATA;
                }
                const std::uint8_t byte_a = in.get8();
                const std::uint8_t byte_b = in.get8();
                if (byte_a == 0 && byte_b == 0 && total_blocks == 0) {
                    return 0;
                }
                --total_blocks;
                if ((byte_b & 0xfc) == 0x84) {
                    skip_blocks = ((byte_b - 0x84) << 8) + byte_a - 1;
                    continue;
                }
                if (!block(in, block_x * 4, block_y * 4 + 3, byte_a, byte_b)) {
                    return ERROR_INVALIDDATA;
                }
            }
        }
        return 0;
    }

    void put16(int x, int y, std::uint16_t color) {
        std::uint8_t *p = frame_.data[0].data() + static_cast<std::size_t>(y) * frame_.linesize[0] + static_cast<std::size_t>(x) * 2;
        p[0] = static_cast<std::uint8_t>(color & 0xff);
        p[1] = static_cast<std::uint8_t>(color >> 8);
    }

    void put8(int x, int y, std::uint8_t color) {
        frame_.data[0][static_cast<std::size_t>(y) * frame_.linesize[0] + static_cast<std::size_t>(x)] = color;
    }

    int decode_16bit(CodecContext &avctx, const std::vector<std::uint8_t> &buf) {
        ByteReader in(buf);
        return walk_blocks(avctx, in, [this](ByteReader &r, int left, int bottom, std::uint8_t byte_a, std::uint8_t byte_b) {
            if (byte_b < 0x80) {
                std::uint16_t flags = static_cast<std::uint16_t>((byte_b << 8) | byte_a);
                if (!r.left(4)) {
                    return false;
                }
                std::uint16_t colors[8];
                colors[0] = r.get16le();
                colors[1] = r.get16le();
                const bool eight_color = (colors[0] & 0x8000) != 0;
                if (eight_color) {
                    if (!r.left(12)) {
                        return false;
                    }
                    for (int i = 2; i < 8; ++i) {
                        colors[i] = r.get16le();
                    }
                }
                for (int pixel_y = 0; pixel_y < 4; ++pixel_y) {
                    for (int pixel_x = 0; pixel_x < 4; ++pixel_x, flags >>= 1) {
                        const int bit = (flags & 1) ^ 1;
                        const int index = eight_color ? ((pixel_y & 2) << 1) + (pixel_x & 2) + bit : bit;
                        put16(left + pixel_x, bottom - pixel_y, colors[index]);
                    }
                }
                return true;
            }
            const std::uint16_t color = static_cast<std::uint16_t>((byte_b << 8) | byte_a);
            for (int pixel_y = 0; pixel_y < 4; ++pixel_y) {
                for (int pixel_x = 0; pixel_x < 4; ++pixel_x) {
                    put16(left + pixel_x, bottom - pixel_y, color);
                }
            }
            return true;
        });
    }

    int decode_8bit(CodecContext &avctx, const std::vector<std::uint8_t> &buf) {
        ByteReader in(buf);
        return walk_blocks(avctx, in, [this](ByteReader &r, int left, int bottom, std::uint8_t byte_a, std::uint8_t byte_b) {
            if (byte_b < 0x80 || byte_b >= 0x90) {
                std::uint16_t flags = static_cast<std::uint16_t>((byte_b << 8) | byte_a);
                const bool eight_color = byte_b >= 0x90;
                const int count = eight_color ? 8 : 2;
                if (!r.left(static_cast<std::size_t>(count))) {
                    return false;
                }
                std::uint8_t colors[8];
                for (int i = 0; i < count; ++i) {
                    colors[i] = r.get8();
                }
                for (int pixel_y = 0; pixel_y < 4; ++pixel_y) {
                    for (int pixel_x = 0; pixel_x < 4; ++pixel_x, flags >>= 1) {
                        const int bit = (flags & 1) ^ 1;
                        const int index = eight_color ? ((pixel_y & 2) << 1) + (pixel_x & 2) + bit : bit;
                        put8(left + pixel_x, bottom - pixel_y, colors[index]);
                    }
                }
                return true;
            }
            for (int pixel_y = 0; pixel_y < 4; ++pixel_y) {
                for (int pixel_x = 0; pixel_x < 4; ++pixel_x) {
                    put8(left + pixel_x, bottom - pixel_y, byte_a);
                }
            }
            return true;
        });
    }

    bool mode_8bit_ = false;
    Frame frame_;
};

const CodecRegistrar registrar{Codec{"msvideo1", "Microsoft Video 1 (CRAM)", MediaType::VIDEO, CodecID::MSVIDEO1, CODEC_CAP_DR1,
                                     [] { return std::make_unique<Msvideo1Decoder>(); }}};

}

}
