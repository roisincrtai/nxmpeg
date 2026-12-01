#include "libnxfilter/nxfilter.hpp"
#include "libnxutil/error.hpp"

#include <algorithm>
#include <deque>
#include <mutex>
#include <sstream>

namespace nx {

namespace {

std::mutex &registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::deque<Filter> &registry() {
    static std::deque<Filter> filters;
    return filters;
}

}

void register_filter(Filter filter) {
    std::lock_guard lock(registry_mutex());
    auto &filters = registry();
    auto same = std::find_if(filters.begin(), filters.end(), [&](const Filter &f) { return f.name == filter.name; });
    if (same != filters.end()) {
        *same = std::move(filter);
    } else {
        filters.push_back(std::move(filter));
    }
}

const Filter *get_filter_by_name(const std::string &name) {
    std::lock_guard lock(registry_mutex());
    for (const auto &f : registry()) {
        if (f.name == name) {
            return &f;
        }
    }
    return nullptr;
}

std::vector<const Filter *> filter_iterate() {
    std::lock_guard lock(registry_mutex());
    std::vector<const Filter *> list;
    for (const auto &f : registry()) {
        list.push_back(&f);
    }
    return list;
}

std::string filter_option(const std::string &args, const std::string &key, std::size_t position) {
    std::stringstream stream(args);
    std::string item;
    std::size_t index = 0;
    while (std::getline(stream, item, ':')) {
        const auto eq = item.find('=');
        if (eq != std::string::npos) {
            if (item.substr(0, eq) == key) {
                return item.substr(eq + 1);
            }
        } else if (index == position) {
            return item;
        }
        ++index;
    }
    return {};
}

int FilterContext::forward(Frame &frame) {
    if (output == nullptr) {
        queue.push_back(std::move(frame));
        return 0;
    }
    return output->priv->filter_frame(*output, frame);
}

std::unique_ptr<FilterGraph> FilterGraph::alloc() {
    return std::unique_ptr<FilterGraph>(new FilterGraph());
}

int FilterGraph::create_filter(FilterContext **out, const Filter *filter, const std::string &name, const std::string &args) {
    if (filter == nullptr || !filter->create) {
        return ERROR_FILTER_NOT_FOUND;
    }
    auto ctx = std::make_unique<FilterContext>();
    ctx->filter = filter;
    ctx->name = name;
    ctx->graph = this;
    ctx->priv = filter->create();
    const int ret = ctx->priv->init(*ctx, args);
    if (ret < 0) {
        return ret;
    }
    if (out != nullptr) {
        *out = ctx.get();
    }
    filters.push_back(std::move(ctx));
    configured_ = false;
    return 0;
}

int FilterGraph::link(FilterContext *src, unsigned srcpad, FilterContext *dst, unsigned dstpad) {
    if (src == nullptr || dst == nullptr || srcpad != 0 || dstpad != 0 || src->output || dst->input) {
        return ERROR_EINVAL;
    }
    if ((src->filter->flags & FILTER_FLAG_SINK) || (dst->filter->flags & FILTER_FLAG_SOURCE)) {
        return ERROR_EINVAL;
    }
    src->output = dst;
    dst->input = src;
    configured_ = false;
    return 0;
}

int FilterGraph::config() {
    for (const auto &f : filters) {
        if (!(f->filter->flags & FILTER_FLAG_SOURCE) && f->input == nullptr) {
            return ERROR_EINVAL;
        }
        if (!(f->filter->flags & FILTER_FLAG_SINK) && f->output == nullptr) {
            return ERROR_EINVAL;
        }
    }
    configured_ = true;
    return 0;
}

int buffersrc_add_frame(FilterContext *ctx, const Frame *frame) {
    if (ctx == nullptr || !(ctx->filter->flags & FILTER_FLAG_SOURCE)) {
        return ERROR_EINVAL;
    }
    if (frame == nullptr) {
        for (FilterContext *c = ctx; c != nullptr; c = c->output) {
            c->eof = true;
        }
        return 0;
    }
    Frame copy = *frame;
    return ctx->priv->filter_frame(*ctx, copy);
}

int buffersink_get_frame(FilterContext *ctx, Frame &frame) {
    if (ctx == nullptr || !(ctx->filter->flags & FILTER_FLAG_SINK)) {
        return ERROR_EINVAL;
    }
    if (ctx->queue.empty()) {
        return ctx->eof ? ERROR_EOF : ERROR_EAGAIN;
    }
    frame = std::move(ctx->queue.front());
    ctx->queue.pop_front();
    return 0;
}

}
