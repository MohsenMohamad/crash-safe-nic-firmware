#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "host/checks/spec.hpp"

namespace nic::checks {

struct Access {
    std::uint32_t address = 0;
    std::uint32_t value = 0;
    std::uint64_t number = 0;
    bool write = false;
};

/// What the last service of each event read. No value: not known, so the sweep may
/// find a difference or not. ERR_STICKY is not here, because it is always expected
/// to be 0.
struct LastService {
    static constexpr std::size_t kMaxQueues = 9;

    std::optional<std::uint32_t> host_state;
    std::array<std::optional<std::uint32_t>, kMaxQueues> queue_state;
    std::array<std::optional<std::uint32_t>, kMaxQueues> queue_host;
    std::optional<std::uint32_t> command_state;
    std::optional<std::uint32_t> command_number;
    std::optional<std::uint32_t> table_idle;  ///< 1 if TBL_OLDEST equals TBL_GEN
    std::optional<std::uint32_t> mailbox_state;
    std::optional<std::uint32_t> link_state;
    std::optional<std::uint32_t> link_rate;
};

struct SweepProblem {
    std::string field;
    std::string expected;
    std::string actual;
};

/// The events whose software-pending bit the sweep sets. `possible` contains
/// `certain`. They differ when a level or a pending bit changed between two reads
/// and the record cannot tell which one the firmware used.
struct SweepResult {
    std::uint32_t certain = 0;
    std::uint32_t possible = 0;
    std::optional<SweepProblem> problem;
};

/// LOP-05 on the accesses that follow the clear of a sweeping TIMER pass.
[[nodiscard]] SweepResult judge_sweep(std::span<const Access> accesses, const LastService& last,
                                      std::uint32_t queues);

}  // namespace nic::checks
