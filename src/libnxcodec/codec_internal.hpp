#pragma once

#include "libnxcodec/nxcodec.hpp"
#include "libnxutil/error.hpp"

namespace nx {

class CodecImpl {
public:
    virtual ~CodecImpl() = default;

    virtual int init(CodecContext &) { return 0; }
    virtual int init(CodecContext &avctx, const Dictionary &) { return init(avctx); }
    virtual bool uses_receive_frame() const { return false; }
    virtual int decode(CodecContext &, Frame &, int &got_frame, const Packet &) {
        got_frame = 0;
        return ERROR_PATCHWELCOME;
    }
    virtual int receive_frame(CodecContext &, Frame &) { return ERROR_PATCHWELCOME; }
    virtual int decode_subtitle(CodecContext &, Subtitle &, int &got_sub, const Packet &) {
        got_sub = 0;
        return ERROR_PATCHWELCOME;
    }
    virtual void flush(CodecContext &) {}
};

}
