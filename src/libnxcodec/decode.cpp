#include "libnxcodec/codec_internal.hpp"

namespace nx {

std::unique_ptr<CodecContext> CodecContext::alloc_context3(const Codec *codec) {
    return std::unique_ptr<CodecContext>(new CodecContext(codec));
}

CodecContext::CodecContext(const Codec *c) : codec(c) {
    if (c != nullptr) {
        codec_type = c->type;
        codec_id = c->id;
    }
}

CodecContext::~CodecContext() = default;

int CodecContext::open2(const Dictionary *options) {
    if (codec == nullptr || !codec->create) {
        return ERROR_DECODER_NOT_FOUND;
    }
    impl_ = codec->create();
    if (!impl_) {
        return ERROR_ENOMEM;
    }
    const Dictionary none;
    const int ret = impl_->init(*this, options != nullptr ? *options : none);
    if (ret < 0) {
        impl_.reset();
        return ret;
    }
    opened_ = true;
    return 0;
}

int CodecContext::send_packet(const Packet *packet) {
    if (!opened_) {
        return ERROR_EINVAL;
    }
    if (draining_) {
        return ERROR_EOF;
    }
    if (packet == nullptr || packet->data.empty()) {
        draining_ = true;
        return 0;
    }
    if (queue_.size() >= 8) {
        return ERROR_EAGAIN;
    }
    queue_.push_back(*packet);
    return 0;
}

int CodecContext::get_packet(Packet &packet) {
    if (queue_.empty()) {
        return draining_ ? ERROR_EOF : ERROR_EAGAIN;
    }
    packet = std::move(queue_.front());
    queue_.pop_front();
    return 0;
}

int CodecContext::receive_frame(Frame &frame) {
    if (!opened_) {
        return ERROR_EINVAL;
    }
    if (impl_->uses_receive_frame()) {
        frame.unref();
        return impl_->receive_frame(*this, frame);
    }
    while (true) {
        Packet packet;
        const int got = get_packet(packet);
        if (got < 0) {
            return got;
        }
        frame.unref();
        int got_frame = 0;
        const int ret = impl_->decode(*this, frame, got_frame, packet);
        if (ret < 0) {
            return ret;
        }
        if (got_frame) {
            if (frame.pts == NOPTS_VALUE) {
                frame.pts = packet.pts;
            }
            frame.pkt_dts = packet.dts;
            if (frame.duration == 0) {
                frame.duration = packet.duration;
            }
            frame.time_base = pkt_timebase;
            return 0;
        }
    }
}

int CodecContext::decode_subtitle2(Subtitle &subtitle, int &got_sub_ptr, const Packet &packet) {
    got_sub_ptr = 0;
    if (!opened_) {
        return ERROR_EINVAL;
    }
    subtitle_free(subtitle);
    const int ret = impl_->decode_subtitle(*this, subtitle, got_sub_ptr, packet);
    if (ret >= 0 && got_sub_ptr && subtitle.pts == NOPTS_VALUE && packet.pts != NOPTS_VALUE) {
        subtitle.pts = rescale_q(packet.pts, pkt_timebase, TIME_BASE_Q);
    }
    return ret;
}

void CodecContext::flush_buffers() {
    queue_.clear();
    draining_ = false;
    if (impl_) {
        impl_->flush(*this);
    }
}

int parameters_to_context(CodecContext &c, const CodecParameters &p) {
    c.codec_type = p.codec_type;
    c.codec_id = p.codec_id;
    c.codec_tag = p.codec_tag;
    c.extradata = p.extradata;
    c.bit_rate = p.bit_rate;
    c.bits_per_coded_sample = p.bits_per_coded_sample;
    c.bits_per_raw_sample = p.bits_per_raw_sample;
    c.profile = p.profile;
    c.level = p.level;
    if (p.codec_type == MediaType::VIDEO) {
        c.width = p.width;
        c.height = p.height;
        c.pix_fmt = static_cast<PixelFormat>(p.format);
        c.sample_aspect_ratio = p.sample_aspect_ratio;
        c.framerate = p.framerate;
    } else if (p.codec_type == MediaType::AUDIO) {
        c.sample_rate = p.sample_rate;
        c.ch_layout = p.ch_layout;
        c.sample_fmt = static_cast<SampleFormat>(p.format);
        c.block_align = p.block_align;
        c.frame_size = p.frame_size;
    }
    return 0;
}

int parameters_from_context(CodecParameters &p, const CodecContext &c) {
    p.codec_type = c.codec_type;
    p.codec_id = c.codec_id;
    p.codec_tag = c.codec_tag;
    p.extradata = c.extradata;
    p.bit_rate = c.bit_rate;
    p.bits_per_coded_sample = c.bits_per_coded_sample;
    p.bits_per_raw_sample = c.bits_per_raw_sample;
    p.profile = c.profile;
    p.level = c.level;
    if (c.codec_type == MediaType::VIDEO) {
        p.width = c.width;
        p.height = c.height;
        p.format = static_cast<int>(c.pix_fmt);
        p.sample_aspect_ratio = c.sample_aspect_ratio;
        p.framerate = c.framerate;
    } else if (c.codec_type == MediaType::AUDIO) {
        p.sample_rate = c.sample_rate;
        p.ch_layout = c.ch_layout;
        p.format = static_cast<int>(c.sample_fmt);
        p.block_align = c.block_align;
        p.frame_size = c.frame_size;
    }
    return 0;
}

}
