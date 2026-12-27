#include "model/limiter.hpp"

#include <algorithm>
#include <cstdint>

namespace nic {
namespace {

/// Fits for every number of bytes that Q_BURST can hold.
constexpr std::uint64_t tokens_for(std::uint32_t bytes) { return std::uint64_t{8'000'000} * bytes; }
static_assert(tokens_for(0xFFFFFFFF) / 8'000'000 == 0xFFFFFFFF);

constexpr std::uint64_t divided_up(std::uint64_t value, std::uint64_t by) {
    return (value / by) + (value % by == 0 ? 0 : 1);
}

}  // namespace

void Bucket::flow_until(std::uint64_t now_ns) {
    const std::uint64_t time = now_ns - since_ns_;
    const std::uint64_t room = tokens_for(depth_bytes_) - tokens_;
    since_ns_ = now_ns;
    if (rate_kbit_ == 0) {
        return;
    }
    // Compared as times, because the product can overflow.
    tokens_ += time >= divided_up(room, rate_kbit_) ? room : time * rate_kbit_;
}

void Bucket::fill(std::uint64_t now_ns) {
    since_ns_ = now_ns;
    tokens_ = tokens_for(depth_bytes_);
}

void Bucket::set_rate(std::uint32_t rate_kbit, std::uint64_t now_ns) {
    flow_until(now_ns);
    rate_kbit_ = rate_kbit;
}

void Bucket::set_depth(std::uint32_t depth_bytes, std::uint64_t now_ns) {
    flow_until(now_ns);
    depth_bytes_ = depth_bytes;
    tokens_ = std::min(tokens_, tokens_for(depth_bytes));
}

bool Bucket::take(std::uint32_t frame_bytes, std::uint64_t now_ns) {
    flow_until(now_ns);
    if (tokens_ < tokens_for(frame_bytes)) {
        return false;
    }
    tokens_ -= tokens_for(frame_bytes);
    return true;
}

std::uint64_t Bucket::ready_ns(std::uint32_t frame_bytes) const {
    const std::uint64_t needed = tokens_for(frame_bytes);
    if (needed <= tokens_) {
        return since_ns_;
    }
    if (rate_kbit_ == 0 || frame_bytes > depth_bytes_) {
        return NEVER;
    }
    return since_ns_ + divided_up(needed - tokens_, rate_kbit_);
}

}  // namespace nic
