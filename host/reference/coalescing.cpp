#include "host/reference/coalescing.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>

#include "host/reference/settings.hpp"

namespace nic::reference {
namespace {

constexpr std::uint64_t kNsPerUs = 1'000;

/// COA-01: with a value of 0 nothing is collected.
bool is_on(const Coalescing& setting) { return setting.packets != 0 && setting.usecs != 0; }

}  // namespace

void Unreported::count(std::uint64_t now_ns) {
    if (number_ == 0) {
        first_ns_ = now_ns;
        expired_ns_.reset();
    }
    ++number_;
}

std::optional<Unreported::Reason> Unreported::use(std::uint64_t now_ns, const Coalescing& setting) {
    count(now_ns);
    if (is_on(setting) && number_ < setting.packets) {
        return std::nullopt;
    }
    report();
    return is_on(setting) ? Reason::count : Reason::each_chain;
}

void Unreported::use_quietly(std::uint64_t now_ns) { count(now_ns); }

std::optional<Unreported::Reason> Unreported::change(std::uint64_t now_ns,
                                                     const Coalescing& setting) {
    if (number_ == 0) {
        return std::nullopt;
    }
    const auto timer = due_ns(setting);
    if (timer && *timer > now_ns && number_ < setting.packets) {
        return std::nullopt;
    }
    report();
    return Reason::setting;
}

std::optional<std::uint64_t> Unreported::due_ns(const Coalescing& setting) const {
    if (number_ == 0 || !is_on(setting)) {
        return std::nullopt;
    }
    const std::uint64_t due = first_ns_ + (setting.usecs * kNsPerUs);
    return expired_ns_ ? std::min(due, *expired_ns_) : due;
}

void Unreported::expire(std::uint64_t now_ns, const Coalescing& setting) {
    if (due_ns(setting)) {
        expired_ns_ = now_ns;
    }
}

std::uint32_t Unreported::report() { return std::exchange(number_, 0); }

}  // namespace nic::reference
