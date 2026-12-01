#pragma once

#include <string>

namespace nx {

constexpr int ERROR_EAGAIN = -11;
constexpr int ERROR_ENOMEM = -12;
constexpr int ERROR_EINVAL = -22;
constexpr int ERROR_ENOSYS = -78;
constexpr int ERROR_EOF = -0x4e580001;
constexpr int ERROR_INVALIDDATA = -0x4e580002;
constexpr int ERROR_DECODER_NOT_FOUND = -0x4e580003;
constexpr int ERROR_DEMUXER_NOT_FOUND = -0x4e580004;
constexpr int ERROR_FILTER_NOT_FOUND = -0x4e580005;
constexpr int ERROR_STREAM_NOT_FOUND = -0x4e580006;
constexpr int ERROR_PATCHWELCOME = -0x4e580007;
constexpr int ERROR_IO = -5;
constexpr int ERROR_BUG = -0x4e580008;
constexpr int ERROR_EXTERNAL = -0x4e580009;

std::string err2str(int error);

}
