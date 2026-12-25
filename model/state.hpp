#pragma once

#include <array>
#include <cstdint>

#include "interface/registers.h"

namespace nic {

/// Everything that changes after power-on, so that one copy holds all of it.
/// The registers have the power-on values of the device interface, except those
/// that depend on the profile.
struct State {
    std::uint64_t now_ns = 0;
    std::uint64_t entries = 0;  ///< Entries recorded, which is the number of the next one.
    bool closed = false;

    std::uint32_t start_cause = 0;
    std::uint32_t boot_count = 0;
    std::uint32_t timer_cmp = 0;
    bool timer_on = false;
    std::uint32_t fw_state = 0;

    std::uint32_t events = 0;  ///< EV_PENDING without QUEUE, which follows from queue_events.
    std::uint32_t queue_events = 0;
    std::uint32_t events_to_lose = 0;  ///< Injection: one bit for each armed Stimulus::lose_next.
    std::uint32_t err_sticky = 0;

    std::uint32_t host_state = 0;
    std::array<std::uint32_t, 2> features_offered{};
    std::array<std::uint32_t, 2> features_negotiated{};
    std::uint32_t link_state = 1;
    std::uint32_t link_rate = 0;
    std::uint32_t host_status = 0;
    std::uint32_t cc_state = 0;
    std::uint32_t cc_seq = 0;
    std::uint32_t mb_state = 0;
    std::uint32_t queues_enabled = 0;  ///< Q_HOST, one bit for each queue.
    bool old_generation_held = false;  ///< Injection.

    std::array<std::uint32_t, RETAINED_SIZE / sizeof(std::uint32_t)> retained{};
};

}  // namespace nic
