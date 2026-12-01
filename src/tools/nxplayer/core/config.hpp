#pragma once

#include <map>
#include <string>

namespace nxplayer {

class Config {
public:
    int load(const std::string &path);
    std::string command(const std::string &key) const;
    const std::string &error() const { return error_; }

private:
    std::map<std::string, std::string> input_;
    std::string error_;
};

}
