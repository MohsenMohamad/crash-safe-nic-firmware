// Commands that come through the control queue. The slot itself is in slot_test.cpp.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <numeric>
#include <vector>

#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/recording.hpp"
#include "model/tests/traffic.hpp"

namespace nic {
namespace {

constexpr std::uint32_t kRun = 1;
constexpr std::uint32_t kError = 5;
constexpr std::uint32_t kStatusShift = 16;

class ControlQueue : public EachTraffic {
  public:
    [[nodiscard]] static std::vector<std::uint8_t> command(std::size_t size) {
        std::vector<std::uint8_t> bytes(size);
        std::ranges::iota(bytes, std::uint8_t{1});
        return bytes;
    }
    [[nodiscard]] std::uint8_t byte(std::uint64_t address) {
        return t.ram.load<std::uint8_t>(address);
    }

    std::uint32_t queue = t.control();
};

INSTANTIATE_TEST_SUITE_P(Queues, ControlQueue, testing::Values(Profile::primary, Profile::small),
                         profile_name);

TEST_P(ControlQueue, OneCommand) {
    t.start(queue);
    t.device->write(at(REG_EV_PENDING), 0xFFFFFFFF);
    const std::uint64_t status = t.offer_command(command(5));
    t.ram.store<std::uint8_t>(status, 0xEE);
    const std::uint64_t used = t.rings.at(queue).setup().used;
    static_cast<void>(t.recording.take());
    const std::uint64_t begin = t.now();
    t.device->ring_doorbell(queue);
    t.device->run_until(begin + 1'000);
    EXPECT_EQ(t.device->peek(REG_CC_STATE), 0);
    t.run_through(begin + 1'000);
    EXPECT_EQ(t.recording.take(), (Entries{about(begin, Observed::available_index, queue, 1),
                                           about(begin, Observed::fetch, queue),
                                           dma_begin(begin, queue, 0, DmaStep::data),
                                           dma_end(begin + 1'000, queue, 0, DmaStep::data),
                                           level(begin + 1'000, at(REG_CC_SEQ), 1),
                                           level(begin + 1'000, at(REG_CC_STATE), 0x00050001),
                                           event(begin + 1'000, EVENT_CTRL)}));
    EXPECT_EQ(t.device->read(COMMAND_BASE), 0x04030201);
    EXPECT_EQ(t.device->read(COMMAND_BASE + 4) & 0xFFU, 5);
    t.run(5'000);
    EXPECT_EQ(t.peek(queue, REG_Q_AGE_US), 0);  // Nothing runs while the command waits.
    EXPECT_EQ(t.peek(queue, REG_Q_INFLIGHT), 1);
    t.device->write(at(REG_EV_PENDING), 0xFFFFFFFF);
    static_cast<void>(t.recording.take());

    const std::uint64_t done = t.now();
    const std::uint32_t value = (1U << kStatusShift) | 1U;
    t.device->write(at(REG_CC_DONE), value);
    t.device->run_until(done + 1'000);
    EXPECT_EQ(byte(status), 0xEE);
    t.run(1);
    EXPECT_EQ(byte(status), 1);
    t.device->run_until(done + 2'000);
    EXPECT_EQ(t.rings.at(queue).used_index(), 0);
    t.run(1);
    EXPECT_EQ(t.recording.take(),
              (Entries{write(done, at(REG_CC_DONE), value), event(done, EVENT_CTRL),
                       dma_begin(done, queue, 0, DmaStep::status),
                       dma_end(done + 1'000, queue, 0, DmaStep::status),
                       about(done + 1'000, Observed::guest_write, queue, 1, status),
                       dma_begin(done + 1'000, queue, 0, DmaStep::element),
                       dma_begin(done + 1'000, queue, 0, DmaStep::index),
                       dma_end(done + 2'000, queue, 0, DmaStep::element),
                       about(done + 2'000, Observed::guest_write, queue, 8, used + 4),
                       about(done + 2'000, Observed::used_element, queue),
                       dma_end(done + 2'000, queue, 0, DmaStep::index),
                       about(done + 2'000, Observed::guest_write, queue, 2, used + 2),
                       about(done + 2'000, Observed::used_index, queue, 1),
                       about(done + 2'000, Observed::available_flags, queue),
                       about(done + 2'000, Observed::notify, queue),
                       about(done + 2'000, Observed::available_index, queue, 1)}));
    EXPECT_EQ(t.rings.at(queue).used(0).length, 1);
    EXPECT_EQ(t.peek(queue, REG_Q_BYTES), 0);
    for (std::uint32_t number = 0; number < 16; ++number) {
        EXPECT_EQ(t.counter(number), 0) << number;
    }
}

TEST_P(ControlQueue, OneCommandAtATime) {
    static_cast<void>(t.offer_command(command(2)));
    static_cast<void>(t.offer_command(command(3)));
    t.start(queue);
    t.run(5'000);
    EXPECT_EQ(t.device->next_fetch(queue), 1);
    const std::uint64_t done = t.now();
    t.device->write(at(REG_CC_DONE), 1);
    static_cast<void>(t.recording.take());
    t.run(10'000);
    EXPECT_EQ(t.take({Observed::fetch}),
              Entries{about(done + 2'000, Observed::fetch, queue, 2, 1)});
    EXPECT_EQ(t.device->peek(REG_CC_SEQ), 2);
    EXPECT_EQ(t.device->peek(REG_CC_STATE), 0x00030001);
}

TEST_P(ControlQueue, WindowTakesTheFirst4096Bytes) {
    for (const std::uint32_t size : {4'095U, 4'096U, 4'097U}) {
        Traffic own{GetParam()};
        static_cast<void>(own.offer_command(command(size)));
        own.start(queue);
        own.run(2'000);
        const std::uint32_t shown = std::min(size, 4'096U);
        EXPECT_EQ(own.device->peek(REG_CC_STATE), (shown << 16U) | (size > 4'096 ? 3U : 1U));
        // Byte `i` holds `i + 1`.
        EXPECT_EQ(own.device->read(COMMAND_BASE + 4'092) & 0x00FFFFFFU, 0xFFFEFD);
    }
}

/// CTL: the driver splits the bytes as it likes. The status goes to the first writable byte.
TEST_P(ControlQueue, CommandOfSeveralBuffers) {
    const std::uint64_t place = t.place(100);
    t.ram.write(place, command(5));
    t.offer(queue, {{.address = place, .length = 1},
                    {.address = place + 1, .length = 0},
                    {.address = place + 1, .length = 4},
                    {.address = 1, .length = 0, .flags = kWrite},
                    {.address = place + 50, .length = 2, .flags = kWrite},
                    {.address = place + 60, .length = 1, .flags = kWrite}});
    t.start(queue);
    t.run(2'000);
    EXPECT_EQ(t.device->read(COMMAND_BASE), 0x04030201);
    t.device->write(at(REG_CC_DONE), (0x77U << kStatusShift) | 1U);
    t.run(5'000);
    EXPECT_EQ(t.ram.read(place + 50, 11), (Frame{0x77, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
    EXPECT_EQ(t.rings.at(queue).used(0).length, 1);
}

/// RNG-16.
TEST_P(ControlQueue, SmallestCommand) {
    const std::uint64_t place = t.place(100);
    const auto state_after = [&](std::uint32_t readable, std::uint32_t writable) {
        Traffic own{GetParam()};
        own.offer(queue, {{.address = place, .length = readable},
                          {.address = place + 50, .length = writable, .flags = kWrite}});
        own.start(queue);
        EXPECT_EQ(own.peek(queue, REG_Q_ERR), own.peek(queue, REG_Q_STATE) == kError ? 7 : 0);
        return own.peek(queue, REG_Q_STATE);
    };
    EXPECT_EQ(state_after(1, 1), kError);
    EXPECT_EQ(state_after(2, 0), kError);
    EXPECT_EQ(state_after(2, 1), kRun);
}

/// CC_DONE for another command leaves the chain where it is.
TEST_P(ControlQueue, WrongNumberStartsNothing) {
    static_cast<void>(t.offer_command(command(2)));
    t.start(queue);
    t.run(2'000);
    static_cast<void>(t.recording.take());
    t.device->write(at(REG_CC_DONE), 2);
    EXPECT_EQ(t.take({Observed::dma_begin}), Entries{});
    EXPECT_EQ(t.device->peek(REG_CC_STATE), 0x00020001);
    t.device->write(at(REG_CC_DONE), 1);
    EXPECT_EQ(t.take({Observed::dma_begin}).size(), 1);
}

/// The slot holds one command. An injected one from before START goes first.
TEST_P(ControlQueue, WaitsForAnInjectedCommand) {
    t.device->post_command(command(9));
    static_cast<void>(t.offer_command(command(2)));
    t.start(queue);
    t.run(5'000);
    EXPECT_EQ(t.device->peek(REG_CC_STATE), 0x00090001);
    t.device->write(at(REG_CC_DONE), 1);
    EXPECT_EQ(t.device->peek(REG_CC_STATE), 0x00020001);
    EXPECT_EQ(t.device->peek(REG_CC_SEQ), 2);
    // The other way round: an injected command between CC_DONE and the end of the chain.
    t.device->write(at(REG_CC_DONE), 2);
    t.device->post_command(command(4));
    t.device->write(at(REG_CC_DONE), 3);
    t.run(5'000);
    EXPECT_EQ(t.rings.at(queue).used_index(), 1);
    EXPECT_FALSE(has_fault(t.recording.take()));
}

/// R9: a restarted firmware finds the command again.
TEST_P(ControlQueue, CommandStaysOverACpuStart) {
    const std::uint64_t status = t.offer_command(command(2));
    t.start(queue);
    t.run(2'000);
    t.device->restart_cpu(2);
    EXPECT_EQ(t.device->peek(REG_CC_STATE), 0x00020001);
    EXPECT_EQ(t.peek(queue, REG_Q_STATE), kRun);
    t.ram.store<std::uint8_t>(status, 0xEE);
    t.device->write(at(REG_CC_DONE), 1);
    t.run(5'000);
    EXPECT_EQ(byte(status), 0);
    EXPECT_EQ(t.rings.at(queue).used_index(), 1);
}

}  // namespace
}  // namespace nic
