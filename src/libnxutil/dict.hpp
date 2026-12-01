#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nx {

class Dictionary {
public:
    void set(const std::string &key, const std::string &value);
    std::optional<std::string> get(const std::string &key) const;
    bool empty() const noexcept { return entries_.empty(); }
    const std::vector<std::pair<std::string, std::string>> &entries() const noexcept { return entries_; }

private:
    std::vector<std::pair<std::string, std::string>> entries_;
};

}
