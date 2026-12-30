#include "firmware/tests/queue_fixture.hpp"

#include <algorithm>
#include <iterator>

#include "firmware/tests/commands.hpp"
#include "interface/registers.h"

std::vector<Access> queue_writes(std::span<const Access> accesses) {
    std::vector<Access> writes;
    std::ranges::copy_if(accesses, std::back_inserter(writes), [](const Access& access) {
        return access.kind == 'W' && access.address >= address_of(REG_QUEUE_BASE) &&
               access.address < address_of(REG_QUEUE_BASE + (9 * REG_QUEUE_STRIDE));
    });
    return writes;
}

std::vector<Access> writes_of(std::uint32_t queue, const std::vector<std::uint32_t>& commands,
                              std::uint32_t rate) {
    std::vector<Access> writes;
    for (const std::uint32_t code : commands) {
        if (queue % 2 == 1 && (code == command::start || code == command::resume)) {
            writes.push_back(writes_queue(queue, REG_Q_RATE, rate));
            writes.push_back(writes_queue(queue, REG_Q_BURST, 3'036));
        }
        writes.push_back(writes_queue(queue, REG_Q_CMD, code));
    }
    return writes;
}

std::vector<Access> record_of(std::uint32_t number, std::uint32_t time, std::uint32_t queue,
                              std::uint32_t command) {
    return {
        writes_retained(0x1000 + (8 * number), time),
        writes_retained(0x1004 + (8 * number), command << 16U | queue << 8U | 3U),
        writes_retained(0x0FFC, number + 1),
    };
}

QueueTest::QueueTest(std::uint32_t time) {
    device.negotiate(offered);
    EXPECT_TRUE(device.start());
    device.settle();
    device.set_time(time);
    device.take_accesses();
}

void QueueTest::enable_all_silently() {
    for (std::uint32_t queue = 0; queue < device.queues(); queue++) {
        enable_silently(queue);
    }
}

void QueueTest::run_queues(const std::vector<std::uint32_t>& queues) {
    for (const std::uint32_t queue : queues) {
        enable_silently(queue);
    }
    device.set_driver_ok();
    device.settle();
    for (const std::uint32_t queue : queues) {
        EXPECT_EQ(state_of(queue), state::run);
        device.set_in_flight(queue);
    }
    device.take_accesses();
}

void QueueTest::visit(std::uint32_t queue, std::uint32_t state, std::uint32_t time) {
    device.set_time(time);
    device.set_in_flight(queue);
    device.set_queue_state(queue, state);
    EXPECT_TRUE(settle().empty());
}

std::vector<Access> QueueTest::pass() {
    device.take_accesses();
    EXPECT_EQ(device.pass(), true);
    return device.take_accesses();
}

std::vector<Access> QueueTest::serve(std::uint32_t event, std::uint32_t time) {
    device.set_time(time);
    device.raise(event);
    if (event == EVENT_QUEUE) {
        device.reg(REG_QUEUE_PENDING) = (1U << device.queues()) - 1;
    }
    return pass();
}

std::vector<Access> QueueTest::settle() {
    device.take_accesses();
    device.settle();
    return queue_writes(device.take_accesses());
}
