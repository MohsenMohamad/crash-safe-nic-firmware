#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <format>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"

namespace nic {

constexpr std::uint32_t at(std::uint32_t offset) { return REGISTER_BASE + offset; }
constexpr std::uint32_t queue_at(std::uint32_t queue, std::uint32_t offset) {
    return at(REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE) + offset);
}
constexpr std::uint32_t setting(std::uint32_t offset) { return SETTINGS_BASE + offset; }
constexpr std::uint32_t bit(std::uint32_t number) { return std::uint32_t{1} << number; }

inline PowerOn with_time(std::uint32_t time_us) {
    PowerOn options;
    options.time_us = time_us;
    return options;
}
inline PowerOn with_seed(std::uint64_t retained_seed) {
    PowerOn options;
    options.retained_seed = retained_seed;
    return options;
}

/// An Observation without its number, which Recording checks.
struct Entry {
    std::uint64_t time_ns = 0;
    Observed kind = Observed::closed;
    std::uint32_t address = 0;
    std::uint32_t value = 0;
    std::uint64_t guest = 0;

    bool operator==(const Entry&) const = default;
};

inline std::string_view name(Observed kind) {
    switch (kind) {
        case Observed::cpu_start:
            return "cpu_start";
        case Observed::pass_begin:
            return "pass_begin";
        case Observed::pass_end:
            return "pass_end";
        case Observed::wait_begin:
            return "wait_begin";
        case Observed::wait_end:
            return "wait_end";
        case Observed::read:
            return "read";
        case Observed::write:
            return "write";
        case Observed::level:
            return "level";
        case Observed::pending:
            return "pending";
        case Observed::lost:
            return "lost";
        case Observed::fault:
            return "fault";
        case Observed::closed:
            return "closed";
        case Observed::classify_begin:
            return "classify_begin";
        case Observed::classify_end:
            return "classify_end";
        case Observed::config_read:
            return "config_read";
        case Observed::available_index:
            return "available_index";
        case Observed::fetch:
            return "fetch";
        case Observed::dma_begin:
            return "dma_begin";
        case Observed::dma_end:
            return "dma_end";
        case Observed::guest_write:
            return "guest_write";
        case Observed::used_element:
            return "used_element";
        case Observed::used_index:
            return "used_index";
        case Observed::available_flags:
            return "available_flags";
        case Observed::notify:
            return "notify";
        case Observed::config_notify:
            return "config_notify";
        case Observed::frame_sent:
            return "frame_sent";
        case Observed::frame_end:
            return "frame_end";
        case Observed::discard:
            return "discard";
        case Observed::refused:
            return "refused";
    }
    return "?";
}

inline void PrintTo(const Entry& entry, std::ostream* out) {
    *out << std::format("\n  {} ns {} {:#010x} {:#x} {:#x}", entry.time_ns, name(entry.kind),
                        entry.address, entry.value, entry.guest);
}

using Entries = std::vector<Entry>;

// Entries as a test expects them.
inline Entry cpu_start(std::uint64_t time_ns, std::uint32_t cause) {
    return {.time_ns = time_ns, .kind = Observed::cpu_start, .value = cause};
}
inline Entry mark(std::uint64_t time_ns, Observed kind) {
    return {.time_ns = time_ns, .kind = kind};
}
inline Entry read(std::uint64_t time_ns, std::uint32_t address, std::uint32_t value) {
    return {.time_ns = time_ns, .kind = Observed::read, .address = address, .value = value};
}
inline Entry write(std::uint64_t time_ns, std::uint32_t address, std::uint32_t value) {
    return {.time_ns = time_ns, .kind = Observed::write, .address = address, .value = value};
}
inline Entry level(std::uint64_t time_ns, std::uint32_t address, std::uint32_t value) {
    return {.time_ns = time_ns, .kind = Observed::level, .address = address, .value = value};
}
inline Entry fault(std::uint64_t time_ns, std::uint32_t address = 0) {
    return {.time_ns = time_ns, .kind = Observed::fault, .address = address};
}
inline Entry begin(std::uint64_t time_ns, std::uint32_t frame, std::uint32_t generation) {
    return {.time_ns = time_ns,
            .kind = Observed::classify_begin,
            .address = frame,
            .value = generation};
}
inline Entry end(std::uint64_t time_ns, std::uint32_t frame, std::uint32_t result) {
    return {.time_ns = time_ns, .kind = Observed::classify_end, .address = frame, .value = result};
}
/// `kind` is `pending` or `lost`.
inline Entry event(std::uint64_t time_ns, std::uint32_t number, Observed kind = Observed::pending) {
    return {.time_ns = time_ns, .kind = kind, .address = at(REG_EV_PENDING), .value = bit(number)};
}
inline Entry queue_event(std::uint64_t time_ns, std::uint32_t queue,
                         Observed kind = Observed::pending) {
    return {
        .time_ns = time_ns, .kind = kind, .address = at(REG_QUEUE_PENDING), .value = bit(queue)};
}

/// Keeps the record and checks that it has no gap and that time never goes back.
class Recording final : public Observer {
  public:
    void observe(const Observation& entry) noexcept override {
        EXPECT_EQ(entry.number, next_number_);
        EXPECT_GE(entry.time_ns, last_ns_);
        next_number_ = entry.number + 1;
        last_ns_ = entry.time_ns;
        entries_.push_back({.time_ns = entry.time_ns,
                            .kind = entry.kind,
                            .address = entry.address,
                            .value = entry.value,
                            .guest = entry.guest});
    }

    /// The entries since the last call.
    [[nodiscard]] Entries take() { return std::exchange(entries_, {}); }

    /// Expects another record, or the same one from an earlier point on.
    void restart(std::uint64_t number = 0, std::uint64_t time_ns = 0) {
        entries_.clear();
        next_number_ = number;
        last_ns_ = time_ns;
    }

    [[nodiscard]] std::uint64_t next_number() const { return next_number_; }

  private:
    Entries entries_;
    std::uint64_t next_number_ = 0;
    std::uint64_t last_ns_ = 0;
};

inline bool has_fault(const Entries& entries) {
    return std::ranges::contains(entries, Observed::fault, &Entry::kind);
}

}  // namespace nic
