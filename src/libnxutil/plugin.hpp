#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace nx {

int load_plugin(const std::filesystem::path &path, std::string *error = nullptr);
int load_plugins(const std::filesystem::path &directory);
std::vector<std::filesystem::path> loaded_plugins();

}
