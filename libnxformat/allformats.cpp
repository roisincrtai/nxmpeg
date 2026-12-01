#include "libnxformat/demux.hpp"

#include <algorithm>
#include <cctype>
#include <deque>
#include <mutex>
#include <sstream>

namespace nx {

namespace {

std::mutex &registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::deque<InputFormat> &registry() {
    static std::deque<InputFormat> formats;
    return formats;
}

}

bool match_ext(const std::string &filename, const std::string &extensions) {
    const auto dot = filename.find_last_of('.');
    if (dot == std::string::npos) {
        return false;
    }
    std::string ext = filename.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::stringstream list(extensions);
    std::string item;
    while (std::getline(list, item, ',')) {
        if (item == ext) {
            return true;
        }
    }
    return false;
}

void register_input_format(InputFormat format) {
    std::lock_guard lock(registry_mutex());
    auto &formats = registry();
    auto same = std::find_if(formats.begin(), formats.end(), [&](const InputFormat &f) { return f.name == format.name; });
    if (same != formats.end()) {
        *same = std::move(format);
    } else {
        formats.push_back(std::move(format));
    }
}

const InputFormat *find_input_format(const std::string &name) {
    std::lock_guard lock(registry_mutex());
    for (const auto &f : registry()) {
        if (f.name == name) {
            return &f;
        }
    }
    return nullptr;
}

std::vector<const InputFormat *> demuxer_iterate() {
    std::lock_guard lock(registry_mutex());
    std::vector<const InputFormat *> list;
    for (const auto &f : registry()) {
        list.push_back(&f);
    }
    return list;
}

const InputFormat *probe_input_format(const ProbeData &probe, int &score) {
    std::lock_guard lock(registry_mutex());
    const InputFormat *best = nullptr;
    score = 0;
    for (const auto &f : registry()) {
        int s = f.read_probe ? f.read_probe(probe) : 0;
        if (s == 0 && !f.extensions.empty() && match_ext(probe.filename, f.extensions)) {
            s = PROBE_SCORE_EXTENSION / 2;
        }
        if (s > score) {
            score = s;
            best = &f;
        }
    }
    return best;
}

}
