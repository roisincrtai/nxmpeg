#include "libnxutil/log.hpp"

#include <atomic>
#include <cstdio>
#include <mutex>

namespace nx {

namespace {

std::atomic<int> g_level{LOG_INFO};
std::mutex g_mutex;
LogCallback g_callback;

}

void log(int level, std::string_view message) {
    if (level > g_level.load()) {
        return;
    }
    std::lock_guard lock(g_mutex);
    if (g_callback) {
        g_callback(level, message);
        return;
    }
    std::fprintf(stderr, "%.*s\n", static_cast<int>(message.size()), message.data());
}

void log_set_level(int level) {
    g_level = level;
}

int log_get_level() {
    return g_level.load();
}

void log_set_callback(LogCallback callback) {
    std::lock_guard lock(g_mutex);
    g_callback = std::move(callback);
}

}
