#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string_view>
#include <utility>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "ring_driver.hpp"
#include "ring_row.hpp"
#include "rings.hpp"
#include "traffic.hpp"

// Chains that a queue takes and returns, with the firmware: W-RNG-01 to W-RNG-07, W-RNG-20,
// W-RNG-22, W-RNG-23, W-RNG-26, W-RNG-30, W-RNG-32.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using nic::DmaStep;
using nic::Observed;
class W_RNG_01 : public RingRow {
  protected:
    /// Queue 1 from index 65,535 on, with this available index at START.
    static RingDriver::Setup from_the_last_index(std::uint16_t available) {
        RingDriver::Setup setup;
        setup.bases = {{1, 65'535}};
        setup.prepare = [available](GuestMemory& memory) {
            for (std::uint32_t slot = 0; slot < 256; ++slot) {
                const auto head = static_cast<std::uint16_t>((slot + 255) % 256);
                memory.offer_transmit(1, head, numbered_frame(14, static_cast<std::uint8_t>(head)));
            }
            memory.set_available(1, available);
        };
        return setup;
    }
};

TEST_F(W_RNG_01, FullRingAcrossTheWrap) {
    RingDriver driver{from_the_last_index(255)};
    trigger_start(driver, 1, "256 chains waited at START");
    driver.run_for(2 * kMillisecond);
    const RingRecord record = driver.record_from_start(1);
    Values heads = {255};
    for (std::uint32_t head = 0; head < 255; ++head) {
        heads.push_back(head);
    }
    EXPECT_EQ(record.values(Observed::fetch, 1), heads);
    ASSERT_EQ(record.times(Observed::fetch, 1).size(), 256U);
    EXPECT_EQ(record.times(Observed::fetch, 1).back(), 448'951U);
    EXPECT_EQ(driver.memory().used(1), 255U);
    EXPECT_EQ(driver.counter(kFetched), 256U);
    EXPECT_EQ(driver.counter(kSent), 256U);
    EXPECT_EQ(driver.queue_value(1, REG_Q_BYTES), 3'584U);
    expect_running(driver, 1);
    driver.finish();
}

TEST_F(W_RNG_01, NeighborOneMore) {
    RingDriver driver{from_the_last_index(256)};
    trigger_start(driver, 1, "257 chains waited at START");
    driver.run_for(kMillisecond);
    expect_error(driver, 1, 1);
    EXPECT_EQ(driver.record().values(Observed::fetch, 1), Values{});
    EXPECT_EQ(driver.memory().used(1), 65'535U);
    driver.finish(RingDriver::Chains::none);
}

class W_RNG_02 : public RingRow {
  protected:
    /// A doorbell with as many chains as the ring has, and one more if `over`.
    void expect_ring(nic::Profile profile, bool control, bool over) {
        RingDriver driver{{.profile = profile}};
        const std::uint32_t queue = control ? driver.control() : 1;
        const std::uint16_t size = driver.memory().ring_size();
        for (std::uint16_t i = 0; i < size; ++i) {
            if (control) {
                driver.memory().offer_command(queue, 0, add_vlan(5));
            } else {
                driver.offer(queue, numbered_frame(14, static_cast<std::uint8_t>(i)));
            }
        }
        if (over) {
            driver.memory().set_available(queue, static_cast<std::uint16_t>(size + 1));
        }
        ring(driver, queue, "a doorbell in RUN");
        if (over) {
            EXPECT_EQ(driver.record().times(Observed::level, spec::queue_reg(queue, REG_Q_ERR)),
                      Times{0});
            expect_error(driver, queue, 1);
            driver.run_for(kMillisecond);
            EXPECT_EQ(driver.record().values(Observed::fetch, queue), Values{});
            EXPECT_EQ(driver.memory().used(queue), 0U);
            driver.finish(RingDriver::Chains::none);
            return;
        }
        driver.run_for(20 * kMillisecond);
        EXPECT_EQ(driver.record().values(Observed::fetch, queue).size(), size);
        EXPECT_EQ(driver.memory().used(queue), size);
        expect_running(driver, queue);
        driver.finish();
    }
};

TEST_F(W_RNG_02, Transmit) { expect_ring(nic::Profile::primary, false, true); }
TEST_F(W_RNG_02, Control) { expect_ring(nic::Profile::primary, true, true); }
TEST_F(W_RNG_02, SmallTransmit) { expect_ring(nic::Profile::small, false, true); }
TEST_F(W_RNG_02, SmallControl) { expect_ring(nic::Profile::small, true, true); }
TEST_F(W_RNG_02, NeighborTransmit) { expect_ring(nic::Profile::primary, false, false); }
TEST_F(W_RNG_02, NeighborControl) { expect_ring(nic::Profile::primary, true, false); }
TEST_F(W_RNG_02, NeighborSmallTransmit) { expect_ring(nic::Profile::small, false, false); }
TEST_F(W_RNG_02, NeighborSmallControl) { expect_ring(nic::Profile::small, true, false); }

class W_RNG_03 : public RingRow {
  protected:
    void expect_return(std::uint16_t base, std::uint64_t element, std::uint8_t head,
                       const Bytes& index) {
        RingDriver::Setup setup;
        setup.bases = {{1, base}};
        RingDriver driver{setup};
        driver.memory().offer_transmit(1, head, numbered_frame(14, 0));
        ring(driver, 1, "a chain at the end of the ring");
        driver.run_for(10 * kMicrosecond);
        const auto writes = driver.record().of(Observed::guest_write, 1);
        ASSERT_EQ(writes.size(), 2U);
        EXPECT_EQ(writes[0].guest, element);
        EXPECT_EQ(writes[0].value, 8U);
        EXPECT_EQ(driver.memory().read(element, 8), (Bytes{head, 0, 0, 0, 0, 0, 0, 0}));
        EXPECT_EQ(writes[1].guest, 0x106002U);
        EXPECT_EQ(writes[1].value, 2U);
        EXPECT_EQ(driver.memory().read(0x106002, 2), index);
        driver.finish();
    }
};

TEST_F(W_RNG_03, LastIndex) { expect_return(65'535, 0x1067FC, 0xFF, {0x00, 0x00}); }
TEST_F(W_RNG_03, NeighborOneBefore) { expect_return(65'534, 0x1067F4, 0xFE, {0xFF, 0xFF}); }

class W_RNG_04 : public RingRow {
  protected:
    void expect_slow_element(bool with_queue_3) {
        RingDriver driver;
        driver.latencies().set(1, DmaStep::element, 200'000);
        driver.offer(1, numbered_frame(60, 0));
        if (with_queue_3) {
            driver.offer(3, numbered_frame(60, 1));
        }
        ring(driver, 1, "an element that takes 200 us");
        if (with_queue_3) {
            driver.doorbell(3);
        }
        driver.run_for(300 * kMicrosecond);
        const RingRecord record = driver.record();
        EXPECT_EQ(record.times(Observed::used_element, 1), Times{201'048});
        EXPECT_EQ(record.times(Observed::used_index, 1), Times{201'048});
        const auto element = record.of(Observed::used_element, 1);
        const auto index = record.of(Observed::used_index, 1);
        ASSERT_EQ(element.size() + index.size(), 2U);
        EXPECT_LT(element.front().number, index.front().number);
        if (with_queue_3) {
            EXPECT_EQ(record.times(Observed::frame_sent, 3), Times{1'096});
            EXPECT_EQ(record.times(Observed::used_index, 3), Times{2'096});
        }
        driver.finish();
    }
};

TEST_F(W_RNG_04, SlowElement) { expect_slow_element(false); }
TEST_F(W_RNG_04, NeighborOtherQueue) { expect_slow_element(true); }

class W_RNG_05 : public RingRow {
  protected:
    /// The driver sets the flags right behind this entry.
    void expect_notify(Observed moment, std::uint32_t flags, std::size_t notifications) {
        RingDriver driver;
        bool changed = false;
        driver.bench().on_entry = [&](const nic::Observation& entry) {
            if (entry.kind == moment && entry.address == 1) {
                driver.memory().set_flags(1, 1);
                changed = true;
            }
        };
        driver.offer(1, numbered_frame(60, 0));
        driver.doorbell(1);
        driver.run_for(10 * kMicrosecond);
        trigger(changed, "the driver sets avail.flags at this moment");
        EXPECT_EQ(driver.record().values(Observed::available_flags, 1), Values{flags});
        EXPECT_EQ(driver.record().times(Observed::notify, 1).size(), notifications);
        EXPECT_EQ(driver.memory().used_flags(1), 0U);
        driver.finish();
    }
};

TEST_F(W_RNG_05, FlagsBehindTheUsedIndex) { expect_notify(Observed::used_index, 1, 0); }
TEST_F(W_RNG_05, NeighborFlagsBehindTheirRead) { expect_notify(Observed::available_flags, 0, 1); }

/// A row with received frames in queue 0.
class ReceiveRow : public RingRow {
  protected:
    /// The first chain of queue 0 has one buffer of this size.
    static RingDriver::Setup first_buffer(std::uint32_t length) {
        RingDriver::Setup setup;
        setup.prepare = [length](GuestMemory& memory) {
            memory.describe(
                0, 0, {.address = buffer(0, 0), .length = length, .flags = kWritable, .next = 0});
        };
        return setup;
    }
};

class W_RNG_06 : public ReceiveRow {};

TEST_F(W_RNG_06, OneBuffer) {
    RingDriver driver;
    driver.receive(numbered_frame(64, 0));
    driver.run_for(10 * kMicrosecond);
    trigger(driver.counter(kReceived) == 1, "a frame of 64 bytes for queue 0");
    EXPECT_EQ(driver.memory().element(0, 0), (Element{.head = 0, .length = 76}));
    EXPECT_EQ(driver.memory().read(buffer(0, 0), kReceiveBytes),
              joined({received(numbered_frame(64, 0)), Bytes(kReceiveBytes - 76, 0xFF)}));
    driver.finish();
}

TEST_F(W_RNG_06, NeighborFourBuffers) {
    const std::vector<std::pair<std::uint64_t, std::uint32_t>> places = {
        {0x10000, 1}, {0x11000, 11}, {0x12000, 5}, {0x13000, 1'513}};
    RingDriver::Setup setup;
    setup.prepare = [&](GuestMemory& memory) {
        std::vector<Descriptor> chain;
        for (const auto& [address, length] : places) {
            memory.write(address, Bytes(length, 0xFF));
            chain.push_back({.address = address, .length = length, .flags = kWritable, .next = 0});
        }
        memory.link(0, 0, chain);
    };
    RingDriver driver{setup};
    driver.receive(numbered_frame(64, 0));
    driver.run_for(10 * kMicrosecond);
    trigger(driver.counter(kReceived) == 1, "a frame for a chain of four buffers");
    EXPECT_EQ(driver.memory().element(0, 0), (Element{.head = 0, .length = 76}));
    Bytes bytes;
    for (const auto& [address, length] : places) {
        bytes.append_range(driver.memory().read(address, length));
    }
    EXPECT_EQ(bytes, joined({received(numbered_frame(64, 0)), Bytes(kReceiveBytes - 76, 0xFF)}));
    driver.finish();
}

class W_RNG_07 : public ReceiveRow {
  protected:
    void expect_first_buffer(std::uint32_t length, bool fits) {
        RingDriver driver{first_buffer(length)};
        const std::uint64_t frame = driver.receive(numbered_frame(64, 0));
        driver.run_for(10 * kMicrosecond);
        trigger(driver.counter(kReceived) == 1, "a frame that needs 76 bytes");
        EXPECT_EQ(driver.record().outcome(frame), fits ? 0U : kBufferSize);
        EXPECT_EQ(driver.record().times(Observed::used_index, 0), Times{fits ? 2'000U : 1'000U});
        EXPECT_EQ(driver.memory().element(0, 0), (Element{.head = 0, .length = fits ? 76U : 0U}));
        // The frame, its used element and the index, or the last two only.
        EXPECT_EQ(driver.record().of(Observed::guest_write, 0).size(), fits ? 3U : 2U);
        if (!fits) {
            EXPECT_EQ(driver.memory().read(buffer(0, 0), kReceiveBytes),
                      Bytes(kReceiveBytes, 0xFF));
        }
        EXPECT_EQ(driver.counter(kDropBufferSize), fits ? 0U : 1U);
        EXPECT_EQ(driver.counter(kDelivered), fits ? 1U : 0U);
        EXPECT_EQ(driver.queue_value(0, REG_Q_BYTES), fits ? 64U : 0U);
        driver.finish();
    }
};

TEST_F(W_RNG_07, OneByteTooFew) { expect_first_buffer(75, false); }
TEST_F(W_RNG_07, NeighborJustEnough) { expect_first_buffer(76, true); }

class W_RNG_20 : public RingRow {
  protected:
    void transmit_lengths(RingDriver& driver) {
        std::uint8_t index = 0;
        for (const std::size_t size : {13U, 14U, 1'518U, 1'519U}) {
            driver.offer(1, numbered_frame(size, index++));
        }
        driver.mark();
        ring(driver, 1, "frames of 13 to 1,519 bytes");
        driver.run_for(10 * kMicrosecond);
        for (std::uint16_t i = 0; i < 4; ++i) {
            EXPECT_EQ(driver.memory().element(1, i), (Element{.head = i, .length = 0}));
        }
        EXPECT_EQ(driver.counter(kFetched), 4U);
        EXPECT_EQ(driver.counter(kWrongLength), 2U);
        EXPECT_EQ(driver.queue_value(1, REG_Q_BYTES), 1'532U);
    }
};

TEST_F(W_RNG_20, Lengths) {
    RingDriver driver;
    transmit_lengths(driver);
    EXPECT_EQ(driver.record().times(Observed::frame_sent, 1), (Times{1'012, 2'227}));
    EXPECT_EQ(driver.record().times(Observed::used_index, 1), (Times{1'000, 2'012, 3'227, 3'227}));
    EXPECT_EQ(driver.counter(kSent), 2U);
    EXPECT_EQ(driver.counter(kSentWithoutLink), 0U);
    ASSERT_EQ(driver.cable().size(), 2U);
    EXPECT_EQ(driver.cable()[0].bytes, numbered_frame(14, 1));
    EXPECT_EQ(driver.cable()[1].bytes, numbered_frame(1'518, 2));
    driver.finish();
}

TEST_F(W_RNG_20, NeighborLinkDown) {
    RingDriver driver;
    driver.card().set_link(false, 0);
    driver.bench().drain();
    transmit_lengths(driver);
    EXPECT_EQ(driver.record().times(Observed::used_index, 1), (Times{1'000, 2'000, 2'000, 2'000}));
    EXPECT_EQ(driver.counter(kSent), 0U);
    EXPECT_EQ(driver.counter(kSentWithoutLink), 2U);
    EXPECT_TRUE(driver.cable().empty());
    driver.finish();
}

/// 1,000 operations of a driver that takes its chains back.
class W_RNG_22 : public RingRow {
  protected:
    /// Queue 3 gets no chain if `quiet`, and its used ring starts with other bytes.
    void expect_untouched(bool quiet, std::uint64_t seed) {
        constexpr std::uint64_t kUsedElements = 0x102000 + (3 * 0x4000) + 4;
        constexpr std::size_t kElements = std::size_t{8} * 256;
        constexpr std::uint32_t kRingSize = 256;
        RingDriver::Setup setup;
        setup.prepare = [quiet](GuestMemory& memory) {
            if (quiet) {
                memory.write(kUsedElements, Bytes(kElements, 0xAB));
            }
        };
        RingDriver driver{setup};
        bool clear = true;
        driver.bench().on_entry = [&](const nic::Observation& /*entry*/) {
            for (std::uint32_t queue = 0; queue <= driver.control(); ++queue) {
                clear = clear && driver.memory().used_flags(queue) == 0;
            }
        };
        std::mt19937_64 random{seed};
        std::uint16_t taken = 0;
        std::uint32_t commands = 0;
        for (int i = 0; i < 1'000; ++i) {
            const auto index = static_cast<std::uint8_t>(i);
            // Without RSS_CONFIG every frame goes to queue 0.
            while (taken != driver.memory().used(0)) {
                const Element element = driver.memory().element(0, taken++);
                driver.memory().offer_receive(0, static_cast<std::uint16_t>(element.head));
            }
            switch (random() % 3) {
                case 0:
                    driver.receive(numbered_frame(14 + (random() % 1'505), index));
                    break;
                case 1: {
                    std::uint32_t queue = 1 + (2 * static_cast<std::uint32_t>(random() % 4));
                    queue = quiet && queue == 3 ? 1 : queue;
                    const auto open = static_cast<std::uint16_t>(driver.memory().available(queue) -
                                                                 driver.memory().used(queue));
                    if (open < kRingSize) {
                        driver.offer(queue, numbered_frame(14 + (random() % 187), index));
                        driver.doorbell(queue);
                    }
                    break;
                }
                default:
                    if (driver.memory().used(8) == driver.memory().available(8)) {
                        driver.post(add_vlan(static_cast<std::uint16_t>(random() % 4'096)));
                        ++commands;
                    }
                    break;
            }
            driver.run_for(random() % 5'001);
        }
        trigger(commands > 10 && driver.counter(kReceived) > 100 && driver.counter(kFetched) > 100,
                "traffic in both directions and commands");
        driver.finish();
        EXPECT_TRUE(clear) << "a byte of used.flags is set";
        if (quiet) {
            EXPECT_EQ(driver.memory().read(kUsedElements, kElements), Bytes(kElements, 0xAB));
            EXPECT_EQ(driver.memory().used(3), 0U);
        }
    }
};

TEST_F(W_RNG_22, FlagsStayClear) { expect_untouched(false, 17); }
TEST_F(W_RNG_22, NeighborQuietQueue) { expect_untouched(true, 17); }

class W_RNG_23 : public RingRow {
  protected:
    void expect_no_fetch(bool full) {
        RingDriver::Setup setup;
        setup.receives = full;
        RingDriver driver{setup};
        trigger_start(driver, 0, "RX rings and no frame");
        driver.run_for(1'000 * kMillisecond);
        for (const std::uint32_t queue : {0U, 2U, 4U, 6U}) {
            EXPECT_EQ(driver.record().values(Observed::fetch, queue), Values{});
            EXPECT_EQ(driver.queue_value(queue, REG_Q_INFLIGHT), 0U);
            EXPECT_EQ(driver.queue_value(queue, REG_Q_AGE_US), 0U);
        }
        for (std::uint32_t queue = 0; queue < 9; ++queue) {
            // START and nothing else.
            EXPECT_EQ(driver.record_from_start(queue).values(Observed::write,
                                                             spec::queue_reg(queue, REG_Q_CMD)),
                      Values{1});
        }
        driver.finish(RingDriver::Chains::none);
    }
};

TEST_F(W_RNG_23, NothingToFetch) { expect_no_fetch(true); }
TEST_F(W_RNG_23, NeighborEmptyRings) { expect_no_fetch(false); }

TEST_F(W_RNG_23, NeighborOneCommandAtATime) {
    RingDriver driver;
    driver.memory().offer_command(8, 0, add_vlan(5));
    driver.memory().offer_command(8, 2, add_vlan(6));
    ring(driver, 8, "two commands and one doorbell");
    driver.run_for(5 * kMillisecond);
    const Times fetches = driver.record().times(Observed::fetch, 8);
    const Times returns = driver.record().times(Observed::used_index, 8);
    ASSERT_EQ(fetches.size(), 2U);
    ASSERT_EQ(returns.size(), 2U);
    EXPECT_EQ(fetches[1], returns[0]);
    driver.finish();
}

class W_RNG_26 : public RingRow {};

TEST_F(W_RNG_26, RingWraps) {
    RingDriver::Setup setup;
    setup.bases = {{1, 65'530}};
    RingDriver driver{setup};
    const Values slots = {250, 251, 252, 253, 254, 255, 0, 1};
    for (const std::uint32_t slot : slots) {
        driver.memory().offer_transmit(1, static_cast<std::uint16_t>(slot),
                                       numbered_frame(14, static_cast<std::uint8_t>(slot)));
    }
    ring(driver, 1, "eight chains across the end of the ring");
    driver.run_for(10 * kMicrosecond);
    EXPECT_EQ(driver.record().values(Observed::fetch, 1), slots);
    EXPECT_EQ(driver.record().values(Observed::used_element, 1), slots);
    EXPECT_EQ(driver.memory().used(1), 2U);
    driver.finish();
}

TEST_F(W_RNG_26, NeighborOtherUsedIndex) {
    RingDriver::Setup setup;
    setup.bases = {{1, 65'530}};
    setup.prepare = [](GuestMemory& memory) { memory.set_used(1, 500); };
    RingDriver driver{setup};
    driver.memory().offer_transmit(1, 250, numbered_frame(14, 0));
    ring(driver, 1, "the used index was 500 at START");
    driver.run_for(10 * kMicrosecond);
    EXPECT_EQ(driver.record().values(Observed::used_element, 1), Values{244});
    EXPECT_EQ(driver.memory().element(1, 244), (Element{.head = 250, .length = 0}));
    EXPECT_EQ(driver.memory().used(1), 501U);
    driver.finish();
}

class W_RNG_30 : public RingRow {
  protected:
    void expect_status(std::uint32_t writable, const Bytes& after) {
        RingDriver driver;
        const std::uint64_t place = buffer(8, 0);
        driver.memory().write(place, joined({add_vlan(5), {0xFF, 0xFF, 0xFF}}));
        driver.memory().offer(
            8, 0,
            {{.address = place, .length = 4, .flags = 0, .next = 0},
             {.address = place + 4, .length = writable, .flags = kWritable, .next = 0}});
        driver.doorbell(8);
        driver.run_for(2 * kMillisecond);
        trigger(driver.bench().commands() == 1, "the command was in the slot");
        EXPECT_EQ(driver.memory().read(place + 4, 3), after);
        EXPECT_EQ(driver.memory().element(8, 0), (Element{.head = 0, .length = 1}));
        driver.finish();
    }
};

TEST_F(W_RNG_30, ThreeWritableBytes) { expect_status(3, {0x00, 0xFF, 0xFF}); }
TEST_F(W_RNG_30, NeighborOneByte) { expect_status(1, {0x00, 0xFF, 0xFF}); }

class W_RNG_32 : public RingRow {
  protected:
    static RingDriver::Setup four_frames() {
        RingDriver::Setup setup;
        setup.prepare = [](GuestMemory& memory) {
            for (std::uint8_t i = 0; i < 4; ++i) {
                memory.offer_transmit(1, i, numbered_frame(1'518, i));
            }
        };
        return setup;
    }
    /// Moves to this time after START of queue 1.
    static void run_behind_start(RingDriver& driver, std::uint64_t time_ns) {
        driver.card().run_until(driver.start_ns(1).value_or(0) + time_ns);
    }
};

TEST_F(W_RNG_32, LinkDownWhileAFrameWaits) {
    RingDriver driver{four_frames()};
    run_behind_start(driver, 600'000);
    driver.card().set_link(false, 0);
    trigger_start(driver, 1, "the link goes down while the third frame waits");
    run_behind_start(driver, 2'000'000);
    EXPECT_EQ(driver.counter(kSentWithoutLink), 1U);
    run_behind_start(driver, 3'000'000);
    const RingRecord record = driver.record_from_start(1);
    EXPECT_EQ(record.times(Observed::fetch, 1), (Times{0, 0, 1'243'626, 2'487'251}));
    EXPECT_EQ(record.times(Observed::frame_sent, 1).size(), 2U);
    const Times returns = record.times(Observed::used_index, 1);
    ASSERT_EQ(returns.size(), 4U);
    EXPECT_EQ(returns[2], 1'245'626U);
    EXPECT_EQ(driver.counter(kSentWithoutLink), 2U);
    driver.finish();
}

TEST_F(W_RNG_32, NeighborLinkUpAgain) {
    RingDriver driver{four_frames()};
    run_behind_start(driver, 300'000);
    driver.card().set_link(false, 0);
    run_behind_start(driver, 900'000);
    driver.card().set_link(true, 10'000'000);
    trigger_start(driver, 1, "the link is up again when the third frame has its tokens");
    run_behind_start(driver, 3'000'000);
    const RingRecord record = driver.record_from_start(1);
    EXPECT_EQ(record.times(Observed::fetch, 1), (Times{0, 0, 1'243'626, 2'487'251}));
    EXPECT_EQ(record.times(Observed::frame_sent, 1).size(), 4U);
    EXPECT_EQ(driver.counter(kSentWithoutLink), 0U);
    driver.finish();
}

}  // namespace
}  // namespace directed
