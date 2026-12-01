#include "libnxutil/error.hpp"

namespace nx {

std::string err2str(int error) {
    switch (error) {
    case 0:
        return "no error";
    case ERROR_EAGAIN:
        return "try again later";
    case ERROR_ENOMEM:
        return "out of memory";
    case ERROR_EINVAL:
        return "bad argument";
    case ERROR_EOF:
        return "end of stream";
    case ERROR_INVALIDDATA:
        return "malformed input data";
    case ERROR_DECODER_NOT_FOUND:
        return "no decoder for this codec";
    case ERROR_DEMUXER_NOT_FOUND:
        return "no demuxer for this format";
    case ERROR_FILTER_NOT_FOUND:
        return "no such filter";
    case ERROR_STREAM_NOT_FOUND:
        return "no matching stream";
    case ERROR_PATCHWELCOME:
        return "feature not supported yet";
    case ERROR_IO:
        return "read or write failed";
    case ERROR_ENOSYS:
        return "operation not available";
    case ERROR_BUG:
        return "internal error";
    case ERROR_EXTERNAL:
        return "system library error";
    default:
        return "error code " + std::to_string(error);
    }
}

}
