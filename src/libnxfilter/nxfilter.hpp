#pragma once

#include "libnxutil/frame.hpp"
#include "libnxutil/nxutil.hpp"

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace nx {

class FilterContext;
class FilterGraph;

class FilterImpl {
public:
    virtual ~FilterImpl() = default;

    virtual int init(FilterContext &, const std::string &) { return 0; }
    virtual int filter_frame(FilterContext &ctx, Frame &frame) = 0;
};

constexpr int FILTER_FLAG_SOURCE = 1 << 0;
constexpr int FILTER_FLAG_SINK = 1 << 1;

struct Filter {
    std::string name;
    std::string description;
    MediaType type = MediaType::UNKNOWN;
    int flags = 0;
    std::function<std::unique_ptr<FilterImpl>()> create;
};

void register_filter(Filter filter);
const Filter *get_filter_by_name(const std::string &name);
std::vector<const Filter *> filter_iterate();

struct FilterRegistrar {
    explicit FilterRegistrar(Filter filter) { register_filter(std::move(filter)); }
};

class FilterContext {
public:
    int forward(Frame &frame);

    const Filter *filter = nullptr;
    std::string name;
    FilterGraph *graph = nullptr;
    FilterContext *output = nullptr;
    FilterContext *input = nullptr;
    std::deque<Frame> queue;
    bool eof = false;
    std::unique_ptr<FilterImpl> priv;
};

class FilterGraph {
public:
    static std::unique_ptr<FilterGraph> alloc();

    int create_filter(FilterContext **out, const Filter *filter, const std::string &name, const std::string &args);
    int link(FilterContext *src, unsigned srcpad, FilterContext *dst, unsigned dstpad);
    int config();

    std::vector<std::unique_ptr<FilterContext>> filters;

private:
    FilterGraph() = default;
    bool configured_ = false;
};

int buffersrc_add_frame(FilterContext *ctx, const Frame *frame);
int buffersink_get_frame(FilterContext *ctx, Frame &frame);

std::string filter_option(const std::string &args, const std::string &key, std::size_t position);

}
