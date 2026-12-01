#pragma once

#include "libnxutil/nxutil.hpp"
#include "libnxutil/rational.hpp"

#include <cstdint>
#include <vector>

namespace nx {

constexpr int PKT_FLAG_KEY = 0x0001;
constexpr int PKT_FLAG_CORRUPT = 0x0002;
constexpr int PKT_FLAG_DISCARD = 0x0004;

struct Packet {
    std::vector<std::uint8_t> data;
    std::int64_t pts = NOPTS_VALUE;
    std::int64_t dts = NOPTS_VALUE;
    int stream_index = 0;
    int flags = 0;
    std::int64_t duration = 0;
    std::int64_t pos = -1;
    Rational time_base{0, 1};

    int size() const noexcept { return static_cast<int>(data.size()); }
    void unref();
};

}
