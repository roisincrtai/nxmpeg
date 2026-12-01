#pragma once

#include <cstdint>
#include <limits>
#include <string_view>

namespace nx {

enum class MediaType {
    UNKNOWN = -1,
    VIDEO,
    AUDIO,
    DATA,
    SUBTITLE,
    ATTACHMENT,
};

constexpr std::int64_t NOPTS_VALUE = std::numeric_limits<std::int64_t>::min();
constexpr std::int64_t TIME_BASE = 1000000;

std::string_view get_media_type_string(MediaType type);

}
