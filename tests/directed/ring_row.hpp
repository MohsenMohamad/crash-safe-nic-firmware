#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <string_view>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "interface/registers.h"
#include "ring_driver.hpp"

/// What the test files with rings have in common.
namespace directed {

using Times = std::vector<std::uint64_t>;
using Values = std::vector<std::uint32_t>;
using Element = GuestMemory::Element;

class RingRow : public Row {
  protected:
    static void expect_error(RingDriver& driver, std::uint32_t queue, std::uint32_t cause) {
        EXPECT_EQ(driver.queue_value(queue, REG_Q_STATE), kError);
        EXPECT_EQ(driver.queue_value(queue, REG_Q_ERR), cause);
    }
    static void expect_running(RingDriver& driver, std::uint32_t queue) {
        EXPECT_EQ(driver.queue_value(queue, REG_Q_STATE), kRun);
        EXPECT_EQ(driver.queue_value(queue, REG_Q_ERR), 0U);
    }
    /// The chains or the change were there when the firmware started the queue.
    void trigger_start(const RingDriver& driver, std::uint32_t queue, std::string_view what) {
        trigger(driver.start_ns(queue).has_value(), what);
    }
    /// Rings the doorbell of a running queue.
    void ring(RingDriver& driver, std::uint32_t queue, std::string_view what) {
        trigger(driver.queue_value(queue, REG_Q_STATE) == kRun, what);
        driver.doorbell(queue);
    }
};

}  // namespace directed
