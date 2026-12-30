#pragma once

// What the tests of the reconciler share: the codes of docs/spec/device-interface.md, "Queue
// states", the accesses of a queue command, and an idle firmware.

#include <gtest/gtest.h>

#include <cstdint>
#include <span>
#include <vector>

#include "firmware/tests/scripted_device.hpp"

namespace state {
constexpr std::uint32_t disabled = 0;
constexpr std::uint32_t run = 1;
constexpr std::uint32_t stopping = 2;
constexpr std::uint32_t aborting = 3;
constexpr std::uint32_t halted = 4;
constexpr std::uint32_t error = 5;
}  // namespace state

namespace command {
constexpr std::uint32_t none = 0;
constexpr std::uint32_t start = 1;
constexpr std::uint32_t stop = 2;
constexpr std::uint32_t abort = 3;
constexpr std::uint32_t resume = 4;
constexpr std::uint32_t release = 5;
constexpr std::uint32_t force = 6;
}  // namespace command

constexpr std::uint32_t control = 8;  // The control queue of the primary profile.
constexpr std::uint32_t dma_deadline = 20'000;
constexpr std::uint32_t sweep_period = 10'000;

// The writes to queue registers among these accesses.
std::vector<Access> queue_writes(std::span<const Access> accesses);

// The writes of these commands to one queue. By QRC-04, START and RESUME of a TX queue come
// behind floor(C / 1,024) and two frames of 1,518 bytes.
std::vector<Access> writes_of(std::uint32_t queue, const std::vector<std::uint32_t>& commands,
                              std::uint32_t rate = 9'765);

// Record 3 of a command, as record `number` of the trace.
std::vector<Access> record_of(std::uint32_t number, std::uint32_t time, std::uint32_t queue,
                              std::uint32_t command);

// An idle firmware that started at time 0, now at `time`. Every queue is DISABLED. The start
// left the records of itself, FATAL, HOST and LINK, so the next one is number 4.
class QueueTest : public testing::Test {
  public:
    explicit QueueTest(std::uint32_t time = 0);

    // The host sets a queue, and nobody notices.
    void enable_silently(std::uint32_t queue) { device.queue_reg(queue, REG_Q_HOST) = 1; }
    void enable_all_silently();

    // The driver is ready, and these queues are in RUN with a chain in flight each.
    void run_queues(const std::vector<std::uint32_t>& queues);
    void run_all() { run_queues({0, 1, 2, 3, 4, 5, 6, 7, 8}); }

    // The queue is in this state with a chain in flight, and a QUEUE pass at `time` reads it.
    void visit(std::uint32_t queue, std::uint32_t state, std::uint32_t time);

    // One pass that runs a handler. Returns its accesses.
    std::vector<Access> pass();
    // The same for this event at this time. For QUEUE every queue is pending.
    std::vector<Access> serve(std::uint32_t event, std::uint32_t time);
    // The writes to queue registers until the firmware is idle.
    std::vector<Access> settle();

    [[nodiscard]] std::uint32_t state_of(std::uint32_t queue) {
        return device.queue_reg(queue, REG_Q_STATE);
    }

    ScriptedDevice device;
};
