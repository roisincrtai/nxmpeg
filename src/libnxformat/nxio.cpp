#include "libnxformat/nxio.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace nx {

namespace {

class FileContext final : public IOContext {
public:
    FileContext(std::string url, std::ifstream stream, std::int64_t size)
        : url_(std::move(url)), stream_(std::move(stream)), size_(size) {}

    int read(std::uint8_t *buf, int size) override {
        if (size <= 0) {
            return 0;
        }
        stream_.clear();
        stream_.read(reinterpret_cast<char *>(buf), size);
        const int got = static_cast<int>(stream_.gcount());
        position_ += got;
        if (got < size) {
            eof_ = true;
        }
        return got;
    }

    std::int64_t seek(std::int64_t offset, int whence) override {
        if (whence == SEEK_SIZE) {
            return size_;
        }
        std::int64_t target = offset;
        if (whence == SEEK_CUR) {
            target = position_ + offset;
        } else if (whence == SEEK_END) {
            target = size_ + offset;
        }
        if (target < 0 || target > size_) {
            return -1;
        }
        stream_.clear();
        stream_.seekg(target);
        position_ = target;
        eof_ = false;
        return target;
    }

    std::int64_t size() const override { return size_; }
    const std::string &url() const override { return url_; }

private:
    std::string url_;
    std::ifstream stream_;
    std::int64_t size_;
    std::int64_t position_ = 0;
};

class MemoryContext final : public IOContext {
public:
    MemoryContext(std::vector<std::uint8_t> bytes, std::string name) : bytes_(std::move(bytes)), url_(std::move(name)) {}

    int read(std::uint8_t *buf, int size) override {
        const std::size_t left = bytes_.size() - std::min(position_, bytes_.size());
        const std::size_t count = std::min<std::size_t>(left, static_cast<std::size_t>(std::max(0, size)));
        if (count > 0) {
            std::memcpy(buf, bytes_.data() + position_, count);
        }
        position_ += count;
        if (static_cast<int>(count) < size) {
            eof_ = true;
        }
        return static_cast<int>(count);
    }

    std::int64_t seek(std::int64_t offset, int whence) override {
        if (whence == SEEK_SIZE) {
            return static_cast<std::int64_t>(bytes_.size());
        }
        std::int64_t target = offset;
        if (whence == SEEK_CUR) {
            target = static_cast<std::int64_t>(position_) + offset;
        } else if (whence == SEEK_END) {
            target = static_cast<std::int64_t>(bytes_.size()) + offset;
        }
        if (target < 0 || target > static_cast<std::int64_t>(bytes_.size())) {
            return -1;
        }
        position_ = static_cast<std::size_t>(target);
        eof_ = false;
        return target;
    }

    std::int64_t size() const override { return static_cast<std::int64_t>(bytes_.size()); }
    const std::string &url() const override { return url_; }

private:
    std::vector<std::uint8_t> bytes_;
    std::string url_;
    std::size_t position_ = 0;
};

}

std::unique_ptr<IOContext> IOContext::open(const std::string &url) {
    std::string path = url;
    if (path.rfind("file:", 0) == 0) {
        path = path.substr(5);
    }
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        return nullptr;
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return nullptr;
    }
    return std::make_unique<FileContext>(url, std::move(stream), static_cast<std::int64_t>(size));
}

std::unique_ptr<IOContext> IOContext::from_memory(std::vector<std::uint8_t> bytes, std::string name) {
    return std::make_unique<MemoryContext>(std::move(bytes), std::move(name));
}

std::int64_t IOContext::tell() {
    return seek(0, SEEK_CUR);
}

std::int64_t IOContext::skip(std::int64_t offset) {
    return seek(offset, SEEK_CUR);
}

unsigned int IOContext::r8() {
    std::uint8_t b = 0;
    return read(&b, 1) == 1 ? b : 0;
}

unsigned int IOContext::rl16() {
    const unsigned int a = r8();
    return a | (r8() << 8);
}

unsigned int IOContext::rl24() {
    const unsigned int a = rl16();
    return a | (r8() << 16);
}

unsigned int IOContext::rl32() {
    const unsigned int a = rl16();
    return a | (rl16() << 16);
}

std::uint64_t IOContext::rl64() {
    const std::uint64_t a = rl32();
    return a | (static_cast<std::uint64_t>(rl32()) << 32);
}

unsigned int IOContext::rb16() {
    const unsigned int a = r8() << 8;
    return a | r8();
}

unsigned int IOContext::rb24() {
    const unsigned int a = rb16() << 8;
    return a | r8();
}

unsigned int IOContext::rb32() {
    const unsigned int a = rb16() << 16;
    return a | rb16();
}

std::uint64_t IOContext::rb64() {
    const std::uint64_t a = static_cast<std::uint64_t>(rb32()) << 32;
    return a | rb32();
}

int IOContext::read_exact(std::uint8_t *buf, int size) {
    int total = 0;
    while (total < size) {
        const int got = read(buf + total, size - total);
        if (got <= 0) {
            break;
        }
        total += got;
    }
    return total;
}

std::vector<std::uint8_t> IOContext::peek(int size) {
    const std::int64_t start = tell();
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::max(0, size)));
    bytes.resize(static_cast<std::size_t>(read_exact(bytes.data(), size)));
    seek(start, SEEK_SET);
    return bytes;
}

}
