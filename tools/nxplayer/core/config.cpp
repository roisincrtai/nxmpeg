#include "config.hpp"

#include "libnxutil/error.hpp"
#include "yaml/yaml.hpp"

#include <fstream>
#include <iterator>

namespace nxplayer {

namespace {

const common::yaml::Node *find(const common::yaml::Node *mapping, const std::string &key) {
    if (mapping == nullptr || mapping->kind != common::yaml::Node::Mapping) {
        return nullptr;
    }
    for (std::size_t i = 0; i + 1 < mapping->items.size(); i += 2) {
        const common::yaml::Node *k = mapping->items[i];
        if (k->kind == common::yaml::Node::Scalar && k->value == key) {
            return mapping->items[i + 1];
        }
    }
    return nullptr;
}

}

int Config::load(const std::string &path) {
    input_.clear();
    error_.clear();
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error_ = "cannot read " + path;
        return nx::ERROR_IO;
    }
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    try {
        const common::yaml::Document document = common::yaml::load_yaml(text);
        const common::yaml::Node *input = find(document.root, "input");
        if (input == nullptr || input->kind != common::yaml::Node::Mapping) {
            error_ = path + ": no input mapping";
            return nx::ERROR_INVALIDDATA;
        }
        for (std::size_t i = 0; i + 1 < input->items.size(); i += 2) {
            const common::yaml::Node *key = input->items[i];
            const common::yaml::Node *value = input->items[i + 1];
            if (key->kind == common::yaml::Node::Scalar && value->kind == common::yaml::Node::Scalar) {
                input_[key->value] = value->value;
            }
        }
    } catch (const common::yaml::YamlError &e) {
        error_ = path + ":" + std::to_string(e.mark.line + 1) + ":" + std::to_string(e.mark.column + 1) + ": " + e.what();
        return nx::ERROR_INVALIDDATA;
    }
    return static_cast<int>(input_.size());
}

std::string Config::command(const std::string &key) const {
    const auto found = input_.find(key);
    return found == input_.end() ? std::string() : found->second;
}

}
