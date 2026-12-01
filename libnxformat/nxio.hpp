#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace nx {

constexpr int SEEK_SIZE = 0x10000;

class IOContext {
public:
    static std::unique_ptr<IOContext> open(const std::string &url);
    static std::unique_ptr<IOContext> from_memory(std::vector<std::uint8_t> bytes, std::string name);
    virtual ~IOContext() = default;

    virtual int read(std::uint8_t *buf, int size) = 0;
    virtual std::int64_t seek(std::int64_t offset, int whence) = 0;
    virtual std::int64_t size() const = 0;
    virtual const std::string &url() const = 0;

    std::int64_t tell();
    std::int64_t skip(std::int64_t offset);
    bool feof() const noexcept { return eof_; }

    unsigned int r8();
    unsigned int rl16();
    unsigned int rl24();
    unsigned int rl32();
    std::uint64_t rl64();
    unsigned int rb16();
    unsigned int rb24();
    unsigned int rb32();
    std::uint64_t rb64();
    int read_exact(std::uint8_t *buf, int size);
    std::vector<std::uint8_t> peek(int size);

protected:
    bool eof_ = false;
};

}
