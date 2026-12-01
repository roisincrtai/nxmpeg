#pragma once

#include <cstdint>

namespace nx {

constexpr std::uint64_t CH_FRONT_LEFT = 1ull << 0;
constexpr std::uint64_t CH_FRONT_RIGHT = 1ull << 1;
constexpr std::uint64_t CH_FRONT_CENTER = 1ull << 2;
constexpr std::uint64_t CH_LOW_FREQUENCY = 1ull << 3;
constexpr std::uint64_t CH_BACK_LEFT = 1ull << 4;
constexpr std::uint64_t CH_BACK_RIGHT = 1ull << 5;
constexpr std::uint64_t CH_SIDE_LEFT = 1ull << 9;
constexpr std::uint64_t CH_SIDE_RIGHT = 1ull << 10;

constexpr std::uint64_t CH_LAYOUT_MONO = CH_FRONT_CENTER;
constexpr std::uint64_t CH_LAYOUT_STEREO = CH_FRONT_LEFT | CH_FRONT_RIGHT;
constexpr std::uint64_t CH_LAYOUT_5POINT1 =
    CH_FRONT_LEFT | CH_FRONT_RIGHT | CH_FRONT_CENTER | CH_LOW_FREQUENCY | CH_SIDE_LEFT | CH_SIDE_RIGHT;

struct ChannelLayout {
    int nb_channels = 0;
    std::uint64_t mask = 0;

    bool operator==(const ChannelLayout &) const = default;
};

ChannelLayout channel_layout_default(int nb_channels);

}
