#pragma once

#include <functional>
#include <string_view>

namespace nx {

constexpr int LOG_QUIET = -8;
constexpr int LOG_PANIC = 0;
constexpr int LOG_FATAL = 8;
constexpr int LOG_ERROR = 16;
constexpr int LOG_WARNING = 24;
constexpr int LOG_INFO = 32;
constexpr int LOG_VERBOSE = 40;
constexpr int LOG_DEBUG = 48;

using LogCallback = std::function<void(int level, std::string_view message)>;

void log(int level, std::string_view message);
void log_set_level(int level);
int log_get_level();
void log_set_callback(LogCallback callback);

}
