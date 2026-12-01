#include "libnxutil/plugin.hpp"
#include "libnxutil/error.hpp"
#include "libnxutil/log.hpp"

#include <algorithm>
#include <dlfcn.h>
#include <mutex>

namespace nx {

namespace {

std::mutex g_mutex;
std::vector<std::filesystem::path> g_loaded;

bool is_plugin_file(const std::filesystem::path &path) {
    const std::string name = path.filename().string();
    const std::string ext = path.extension().string();
    return name.rfind("libnx", 0) == 0 && name.find('_') != std::string::npos && (ext == ".so" || ext == ".dylib");
}

}

int load_plugin(const std::filesystem::path &path, std::string *error) {
    std::error_code ec;
    const auto canonical = std::filesystem::weakly_canonical(path, ec);
    {
        std::lock_guard lock(g_mutex);
        if (std::find(g_loaded.begin(), g_loaded.end(), canonical) != g_loaded.end()) {
            return 0;
        }
    }
    void *handle = dlopen(canonical.string().c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        const char *message = dlerror();
        const std::string text = message ? message : "dlopen failed";
        if (error != nullptr) {
            *error = text;
        }
        log(LOG_ERROR, "plugin " + canonical.string() + ": " + text);
        return ERROR_IO;
    }
    std::lock_guard lock(g_mutex);
    g_loaded.push_back(canonical);
    return 0;
}

int load_plugins(const std::filesystem::path &directory) {
    std::error_code ec;
    std::vector<std::filesystem::path> files;
    for (const auto &entry : std::filesystem::directory_iterator(directory, ec)) {
        if (entry.is_regular_file(ec) && is_plugin_file(entry.path())) {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());
    int loaded = 0;
    for (const auto &file : files) {
        if (load_plugin(file) >= 0) {
            ++loaded;
        }
    }
    return loaded;
}

std::vector<std::filesystem::path> loaded_plugins() {
    std::lock_guard lock(g_mutex);
    return g_loaded;
}

}
