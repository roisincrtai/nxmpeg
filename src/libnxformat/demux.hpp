#pragma once

#include "libnxformat/nxformat.hpp"
#include "libnxutil/error.hpp"

namespace nx {

class DemuxerImpl {
public:
    virtual ~DemuxerImpl() = default;

    virtual int read_header(FormatContext &s) = 0;
    virtual int read_packet(FormatContext &s, Packet &pkt) = 0;
    virtual int read_seek(FormatContext &, int, std::int64_t, int) { return ERROR_PATCHWELCOME; }
};

bool match_ext(const std::string &filename, const std::string &extensions);

}
