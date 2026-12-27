#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <functional>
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

// Rings and chains that no driver may offer: W-RNG-08 to W-RNG-19, W-RNG-27, W-RNG-28,
// W-RNG-35.
namespace directed {
namespace {

namespace spec = nic::checks::spec;
using nic::Observed;
using Prepare = std::function<void(GuestMemory&)>;

constexpr std::uint16_t kReadable = 0;

/// The rows that offer one thing in the ring of queue 1.
class TransmitErrorRow : public RingRow {
  protected:
    std::vector<GuestMemory::Range> regions;

    /// The queue stops at the doorbell and takes nothing.
    void expect_stop(const Prepare& offer, std::uint32_t cause, std::string_view what) {
        RingDriver driver{setup()};
        const std::uint32_t starts = driver.card().peek(REG_BOOT_COUNT);
        offer(driver.memory());
        ring(driver, 1, what);
        EXPECT_EQ(driver.record().times(Observed::level, spec::queue_reg(1, REG_Q_ERR)), Times{0});
        driver.run_for(kMillisecond);
        expect_error(driver, 1, cause);
        EXPECT_EQ(driver.record().values(Observed::fetch, 1), Values{});
        EXPECT_EQ(driver.memory().used(1), 0U);
        EXPECT_EQ(driver.card().peek(REG_BOOT_COUNT), starts);
        driver.finish(RingDriver::Chains::none);
    }
    /// The chain leaves as this frame.
    void expect_frame(const Prepare& offer, const Bytes& frame, std::string_view what) {
        RingDriver driver{setup()};
        offer(driver.memory());
        ring(driver, 1, what);
        driver.run_for(kMillisecond);
        expect_running(driver, 1);
        ASSERT_EQ(driver.cable().size(), 1U);
        EXPECT_EQ(driver.cable()[0].bytes, frame);
        EXPECT_EQ(driver.memory().used(1), 1U);
        EXPECT_EQ(driver.memory().element(1, 0).length, 0U);
        driver.finish();
    }

  private:
    [[nodiscard]] RingDriver::Setup setup() const {
        RingDriver::Setup setup;
        setup.regions = regions;
        return setup;
    }
};

/// The 26 bytes of Z(14, 0) with its header in buffer 0 of queue 1.
Descriptor short_frame(GuestMemory& memory) {
    memory.write(buffer(1, 0), with_header(numbered_frame(14, 0)));
    return {.address = buffer(1, 0), .length = 26, .flags = kReadable, .next = 0};
}

class W_RNG_08 : public TransmitErrorRow {
  protected:
    static Prepare head(std::uint16_t index) {
        return [index](GuestMemory& memory) {
            const Descriptor whole = short_frame(memory);
            if (index < 256) {
                memory.describe(1, index, whole);
            }
            memory.put(1, 0, index);
            memory.set_available(1, 1);
        };
    }
    /// The header alone, and the frame behind `next`.
    static Prepare next(std::uint16_t index) {
        return [index](GuestMemory& memory) {
            (void)short_frame(memory);
            memory.describe(1, 0,
                            {.address = buffer(1, 0), .length = 12, .flags = kNext, .next = index});
            memory.describe(
                1, 255,
                {.address = buffer(1, 0) + 12, .length = 14, .flags = kReadable, .next = 0});
            memory.put(1, 0, 0);
            memory.set_available(1, 1);
        };
    }
};

TEST_F(W_RNG_08, Head) { expect_stop(head(256), 2, "head 256 in a ring of 256"); }
TEST_F(W_RNG_08, Next) { expect_stop(next(256), 2, "a descriptor with next 256"); }
TEST_F(W_RNG_08, NeighborHead) {
    expect_frame(head(255), numbered_frame(14, 0), "head 255 in a ring of 256");
}
TEST_F(W_RNG_08, NeighborNext) {
    expect_frame(next(255), numbered_frame(14, 0), "a descriptor with next 255");
}

class W_RNG_09 : public TransmitErrorRow {};

TEST_F(W_RNG_09, Loop) {
    expect_stop(
        [](GuestMemory& memory) {
            const std::uint64_t place = buffer(1, 0);
            memory.describe(1, 0, {.address = place, .length = 13, .flags = kNext, .next = 1});
            memory.describe(1, 1, {.address = place, .length = 13, .flags = kNext, .next = 0});
            memory.put(1, 0, 0);
            memory.set_available(1, 1);
        },
        3, "two descriptors that point at each other");
}

TEST_F(W_RNG_09, NeighborWholeTable) {
    expect_frame(
        [](GuestMemory& memory) {
            (void)short_frame(memory);
            std::vector<Descriptor> chain(
                256, {.address = buffer(1, 0), .length = 0, .flags = kReadable, .next = 0});
            for (std::uint32_t i = 0; i < 26; ++i) {
                chain[i].address += i;
                chain[i].length = 1;
            }
            memory.offer(1, 0, chain);
        },
        numbered_frame(14, 0), "a chain of all 256 descriptors");
}

class W_RNG_10 : public TransmitErrorRow {
  protected:
    void SetUp() override { regions = {{.address = 0, .size = 0x10000000}}; }
    static Prepare to_the_end(std::uint32_t length) {
        return [length](GuestMemory& memory) {
            memory.offer(
                1, 0,
                {short_frame(memory),
                 {.address = 0x0FFFFFF0, .length = length, .flags = kReadable, .next = 0}});
        };
    }
};

TEST_F(W_RNG_10, OneByteBehindTheRegion) {
    expect_stop(to_the_end(17), 4, "a buffer that passes the end of its region by one byte");
}
TEST_F(W_RNG_10, NeighborUpToItsEnd) {
    expect_frame(to_the_end(16), joined({numbered_frame(14, 0), zeros(16)}),
                 "a buffer up to the end of its region");
}

class W_RNG_12 : public TransmitErrorRow {
  protected:
    void SetUp() override {
        regions = {{.address = 0, .size = 0x10000},
                   {.address = 0x10000, .size = 0x10000},
                   {.address = 0x100000, .size = 0x580000}};
    }
};

TEST_F(W_RNG_12, AcrossTwoRegions) {
    expect_stop(
        [](GuestMemory& memory) {
            memory.offer(1, 0,
                         {short_frame(memory),
                          {.address = 0xFFF0, .length = 32, .flags = kReadable, .next = 0}});
        },
        4, "a buffer in two regions that touch");
}

TEST_F(W_RNG_12, NeighborOneBufferInEach) {
    const Bytes ends(32, 0x5A);
    expect_frame(
        [](GuestMemory& memory) {
            memory.write(0xFFF0, Bytes(16, 0x5A));
            memory.write(0x10000, Bytes(16, 0x5A));
            memory.offer(1, 0,
                         {short_frame(memory),
                          {.address = 0xFFF0, .length = 16, .flags = kReadable, .next = 0},
                          {.address = 0x10000, .length = 16, .flags = kReadable, .next = 0}});
        },
        joined({numbered_frame(14, 0), ends}), "one buffer in each region");
}

class W_RNG_13 : public TransmitErrorRow {
  protected:
    static Prepare table(std::uint16_t flags) {
        return [flags](GuestMemory& memory) {
            memory.write(0x10000, contents());
            (void)short_frame(memory);
            memory.offer(1, 0, {{.address = 0x10000, .length = 32, .flags = flags, .next = 0}});
        };
    }
    /// Buffer 0 of queue 1 with 26 bytes, and an entry of zeros.
    static Bytes contents() {
        return joined({from_hex("00 00 28 00 00 00 00 00 1a 00 00 00 00 00 00 00"), zeros(16)});
    }
};

TEST_F(W_RNG_13, IndirectTable) { expect_stop(table(kIndirect), 5, "an indirect descriptor"); }
TEST_F(W_RNG_13, NeighborTheSameBytes) {
    const Bytes bytes = contents();
    expect_frame(table(kReadable), {bytes.begin() + 12, bytes.end()},
                 "the same 32 bytes as a frame of 20");
}

class W_RNG_14 : public TransmitErrorRow {
  protected:
    static Prepare flags(std::uint16_t second, std::uint16_t third) {
        return [=](GuestMemory& memory) {
            memory.write(0x10000, {0x77, 0x77});
            memory.offer(1, 0,
                         {short_frame(memory),
                          {.address = 0x10000, .length = 1, .flags = second, .next = 0},
                          {.address = 0x10001, .length = 1, .flags = third, .next = 0}});
        };
    }
};

TEST_F(W_RNG_14, ReadableBehindWritable) {
    expect_stop(flags(kWritable, kReadable), 6, "a readable descriptor behind a writable one");
}
TEST_F(W_RNG_14, NeighborWritableAtTheEnd) {
    expect_frame(flags(kReadable, kWritable), joined({numbered_frame(14, 0), {0x77}}),
                 "a writable descriptor at the end");
}

class W_RNG_15 : public TransmitErrorRow {
  protected:
    static Prepare readable(std::uint32_t length) {
        return [length](GuestMemory& memory) {
            memory.offer(
                1, 0, {{.address = buffer(1, 0), .length = length, .flags = kReadable, .next = 0}});
        };
    }
};

TEST_F(W_RNG_15, ShorterThanTheHeader) { expect_stop(readable(11), 7, "11 readable bytes"); }

TEST_F(W_RNG_15, NeighborHeaderAlone) {
    RingDriver driver;
    readable(12)(driver.memory());
    ring(driver, 1, "12 readable bytes");
    driver.run_for(10 * kMicrosecond);
    EXPECT_EQ(driver.record().times(Observed::fetch, 1), Times{0});
    EXPECT_EQ(driver.record().times(Observed::used_index, 1), Times{1'000});
    EXPECT_EQ(driver.memory().element(1, 0), (Element{.head = 0, .length = 0}));
    EXPECT_EQ(driver.counter(kWrongLength), 1U);
    expect_running(driver, 1);
    driver.finish();
}

class W_RNG_16 : public RingRow {
  protected:
    void expect_stop(const std::vector<Descriptor>& chain, std::string_view what) {
        RingDriver driver;
        driver.memory().offer(8, 0, chain);
        ring(driver, 8, what);
        driver.run_for(kMillisecond);
        expect_error(driver, 8, 7);
        EXPECT_EQ(driver.record().values(Observed::fetch, 8), Values{});
        EXPECT_EQ(driver.card().peek(REG_CC_STATE), 0U);
        for (const std::uint32_t bit :
             driver.record().values(Observed::pending, spec::reg(REG_EV_PENDING))) {
            EXPECT_NE(bit, 1U << EVENT_CTRL);
        }
        driver.finish(RingDriver::Chains::none);
    }
};

TEST_F(W_RNG_16, OneReadableByte) {
    expect_stop({{.address = buffer(8, 0), .length = 1, .flags = kReadable, .next = 0},
                 {.address = buffer(8, 1), .length = 1, .flags = kWritable, .next = 0}},
                "a command of one byte");
}
TEST_F(W_RNG_16, NoWritableByte) {
    expect_stop({{.address = buffer(8, 0), .length = 2, .flags = kReadable, .next = 0}},
                "a command without a place for its status");
}
TEST_F(W_RNG_16, NeighborTwoBytes) {
    RingDriver driver;
    driver.memory().offer_command(8, 0, {3, 0});
    ring(driver, 8, "a command of two bytes");
    driver.run_for(2 * kMillisecond);
    EXPECT_EQ(driver.memory().read(buffer(8, 0) + 2, 1), Bytes{1});
    EXPECT_EQ(driver.memory().element(8, 0), (Element{.head = 0, .length = 1}));
    expect_running(driver, 8);
    driver.finish();
}

class W_RNG_18 : public TransmitErrorRow {
  protected:
    /// Descriptor 0 has these flags beside NEXT and this `next`, and descriptor 1 always
    /// `next` 256.
    static Prepare two(std::uint16_t flags, std::uint16_t next) {
        return [=](GuestMemory& memory) {
            memory.describe(1, 0,
                            {.address = 0x10000,
                             .length = 16,
                             .flags = static_cast<std::uint16_t>(kNext | flags),
                             .next = next});
            memory.describe(1, 1, {.address = 0x10000, .length = 16, .flags = kNext, .next = 256});
            memory.put(1, 0, 0);
            memory.set_available(1, 1);
        };
    }
    /// The last 16 addresses are in no region.
    static Prepare outside(std::uint16_t next) {
        return [next](GuestMemory& memory) {
            const Descriptor whole = short_frame(memory);
            memory.describe(
                1, 0, {.address = 0xFFFFFFFFFFFFFFF0, .length = 16, .flags = kNext, .next = next});
            memory.describe(1, 1, whole);
            memory.put(1, 0, 0);
            memory.set_available(1, 1);
        };
    }
};

TEST_F(W_RNG_18, IndirectBeforeABadNext) {
    expect_stop(two(kIndirect, 1), 5, "INDIRECT, and a bad next behind it");
}
TEST_F(W_RNG_18, IndirectWithABadNext) {
    expect_stop(two(kIndirect, 256), 2, "INDIRECT with a bad next of its own");
}
TEST_F(W_RNG_18, IndirectInAShortChain) {
    expect_stop(
        [](GuestMemory& memory) {
            memory.offer(1, 0,
                         {{.address = 0x10000, .length = 5, .flags = kReadable, .next = 0},
                          {.address = 0x10000, .length = 5, .flags = kReadable, .next = 0},
                          {.address = 0x10000, .length = 1, .flags = kIndirect, .next = 0}});
        },
        5, "INDIRECT in a chain of 11 bytes");
}
TEST_F(W_RNG_18, TooManyChainsAndABadHead) {
    expect_stop(
        [](GuestMemory& memory) {
            memory.put(1, 0, 256);
            memory.set_available(1, 257);
        },
        1, "257 chains, the first one with head 256");
}
TEST_F(W_RNG_18, BadNextAndABadAddress) {
    expect_stop(outside(256), 2, "a bad next, and a buffer outside guest memory");
}
TEST_F(W_RNG_18, NeighborBadAddressAlone) {
    expect_stop(outside(1), 4, "a buffer outside guest memory, and a good next");
}
TEST_F(W_RNG_18, NeighborWithoutIndirect) {
    expect_stop(two(kReadable, 1), 2, "a bad next in the second descriptor");
}

class W_RNG_27 : public TransmitErrorRow {
  protected:
    static Prepare last_address(std::uint32_t length) {
        return [length](GuestMemory& memory) {
            memory.write(buffer(1, 0), with_header(numbered_frame(60, 0)));
            memory.offer(
                1, 0,
                {{.address = buffer(1, 0), .length = 12, .flags = kReadable, .next = 0},
                 {.address = ~std::uint64_t{0}, .length = length, .flags = kReadable, .next = 0},
                 {.address = buffer(1, 0) + 12, .length = 60, .flags = kReadable, .next = 0}});
        };
    }
};

TEST_F(W_RNG_27, NoByteAtTheLastAddress) {
    expect_frame(last_address(0), numbered_frame(60, 0), "0 bytes at the last address");
}
TEST_F(W_RNG_27, NeighborOneByte) {
    expect_stop(last_address(1), 4, "one byte at the last address");
}

/// The first chain of queue 0 is this one, and a frame selects it.
class ReceiveErrorRow : public RingRow {
  protected:
    static RingDriver::Setup first_chain(std::uint64_t address, std::uint32_t length) {
        RingDriver::Setup setup;
        setup.prepare = [=](GuestMemory& memory) {
            memory.describe(0, 0,
                            {.address = address, .length = length, .flags = kWritable, .next = 0});
        };
        return setup;
    }
    void expect_stop(RingDriver& driver, std::uint32_t cause) {
        const std::uint64_t frame = driver.receive(numbered_frame(14, 0));
        driver.run_for(kMillisecond);
        trigger(driver.counter(kReceived) == 1, "a frame selects the chain");
        EXPECT_EQ(driver.record().outcome(frame), kRingError);
        expect_error(driver, 0, cause);
        EXPECT_EQ(driver.record().values(Observed::fetch, 0), Values{});
        driver.finish(RingDriver::Chains::none);
    }
};

class W_RNG_11 : public ReceiveErrorRow {};

TEST_F(W_RNG_11, AcrossTheLastAddress) {
    RingDriver driver{first_chain(0xFFFFFFFFFFFFFFF0, 32)};
    expect_stop(driver, 4);
    EXPECT_EQ(driver.memory().read(0, 32), zeros(32));
}
TEST_F(W_RNG_11, NeighborFirstAddress) {
    RingDriver driver{first_chain(0, 32)};
    const std::uint64_t frame = driver.receive(numbered_frame(14, 0));
    driver.run_for(10 * kMicrosecond);
    trigger(driver.counter(kReceived) == 1, "a frame selects the chain");
    EXPECT_EQ(driver.record().outcome(frame), 0U);
    EXPECT_EQ(driver.memory().element(0, 0), (Element{.head = 0, .length = 26}));
    EXPECT_EQ(driver.memory().read(0, 32), joined({received(numbered_frame(14, 0)), zeros(6)}));
    driver.finish();
}

class W_RNG_17 : public ReceiveErrorRow {};

TEST_F(W_RNG_17, NoWritableByte) {
    RingDriver driver{first_chain(buffer(0, 0), 0)};
    expect_stop(driver, 7);
}
TEST_F(W_RNG_17, NeighborOneByte) {
    RingDriver driver{first_chain(buffer(0, 0), 1)};
    const std::uint64_t frame = driver.receive(numbered_frame(14, 0));
    driver.run_for(10 * kMicrosecond);
    trigger(driver.counter(kReceived) == 1, "a frame selects the chain");
    EXPECT_EQ(driver.record().outcome(frame), kBufferSize);
    EXPECT_EQ(driver.memory().element(0, 0), (Element{.head = 0, .length = 0}));
    EXPECT_EQ(driver.memory().used(0), 1U);
    expect_running(driver, 0);
    driver.finish();
}

class W_RNG_19 : public RingRow {
  protected:
    static void offer_five(RingDriver& driver) {
        driver.latencies().normal_ns = 200'000;
        for (std::uint8_t i = 0; i < 5; ++i) {
            driver.offer(1, numbered_frame(60, i));
        }
    }
};

TEST_F(W_RNG_19, ErrorWithChainsInFlight) {
    RingDriver driver;
    offer_five(driver);
    driver.memory().put(1, 3, 256);
    ring(driver, 1, "a bad head behind three chains");
    driver.run_for(500 * kMicrosecond);
    driver.memory().put(1, 3, 3);
    driver.doorbell(1);
    driver.run_for(kMillisecond);
    const RingRecord record = driver.record();
    EXPECT_EQ(record.values(Observed::fetch, 1), (Values{0, 1, 2}));
    EXPECT_EQ(record.times(Observed::fetch, 1), (Times{0, 0, 0}));
    EXPECT_EQ(record.times(Observed::level, spec::queue_reg(1, REG_Q_STATE)), Times{0});
    EXPECT_EQ(record.times(Observed::frame_sent, 1), (Times{200'048, 200'096, 200'144}));
    EXPECT_EQ(record.times(Observed::used_index, 1), (Times{400'048, 400'096, 400'144}));
    EXPECT_EQ(record.values(Observed::used_index, 1), (Values{1, 2, 3}));
    expect_error(driver, 1, 2);
    driver.finish();
}
TEST_F(W_RNG_19, NeighborFiveGoodOnes) {
    RingDriver driver;
    offer_five(driver);
    ring(driver, 1, "five good chains");
    driver.run_for(kMillisecond);
    EXPECT_EQ(driver.memory().used(1), 5U);
    expect_running(driver, 1);
    driver.finish();
}

class W_RNG_28 : public RingRow {
  protected:
    static RingDriver::Setup available(std::uint16_t index) {
        RingDriver::Setup setup;
        setup.prepare = [index](GuestMemory& memory) { memory.set_available(0, index); };
        return setup;
    }
    static Values two_frames(RingDriver& driver) {
        const std::uint64_t first = driver.receive(numbered_frame(64, 0));
        driver.run_for(10 * kMicrosecond);
        const std::uint64_t second = driver.receive(numbered_frame(64, 1));
        driver.run_for(10 * kMicrosecond);
        return {driver.record().outcome(first).value_or(0xFFFFFFFF),
                driver.record().outcome(second).value_or(0xFFFFFFFF)};
    }
};

TEST_F(W_RNG_28, FoundByTheFirstFrame) {
    RingDriver driver{available(257)};
    ring(driver, 0, "257 chains and a doorbell of the RX queue");
    driver.run_for(1'000 * kMillisecond);
    expect_running(driver, 0);
    EXPECT_EQ(two_frames(driver), (Values{kRingError, kNoQueue}));
    expect_error(driver, 0, 1);
    EXPECT_EQ(driver.counter(kReceived), 2U);
    EXPECT_EQ(driver.counter(kDropQueue), 1U);
    EXPECT_EQ(driver.counter(kDropRingError), 1U);
    driver.finish(RingDriver::Chains::none);
}
TEST_F(W_RNG_28, NeighborFullRing) {
    RingDriver driver{available(256)};
    ring(driver, 0, "256 chains and a doorbell of the RX queue");
    driver.run_for(kMillisecond);
    EXPECT_EQ(two_frames(driver), (Values{0, 0}));
    expect_running(driver, 0);
    driver.finish();
}

class W_RNG_35 : public RingRow {
  protected:
    /// The last one of `chains` has head 256.
    static void offer(RingDriver& driver, std::uint16_t chains) {
        for (std::uint16_t i = 0; i < chains; ++i) {
            driver.offer(1, numbered_frame(60, static_cast<std::uint8_t>(i)));
        }
        driver.memory().put(1, static_cast<std::uint16_t>(chains - 1), 256);
    }
    static void expect_stop(RingDriver& driver, std::uint64_t time_ns, std::uint16_t used,
                            std::uint64_t last_ns) {
        driver.run_for(100 * kMicrosecond);
        const RingRecord record = driver.record();
        EXPECT_EQ(record.times(Observed::fetch, 1), Times(used, 0));
        EXPECT_EQ(record.times(Observed::level, spec::queue_reg(1, REG_Q_STATE)), Times{time_ns});
        expect_error(driver, 1, 2);
        EXPECT_EQ(driver.memory().used(1), used);
        EXPECT_EQ(record.times(Observed::used_index, 1).back(), last_ns);
        driver.finish();
    }
};

TEST_F(W_RNG_35, SeenWhenAPlaceIsFree) {
    RingDriver driver;
    offer(driver, 9);
    ring(driver, 1, "a bad head behind eight chains");
    expect_stop(driver, 2'048, 8, 2'384);
}
TEST_F(W_RNG_35, NeighborSeenAtTheDoorbell) {
    RingDriver driver;
    offer(driver, 8);
    ring(driver, 1, "a bad head behind seven chains");
    expect_stop(driver, 0, 7, 2'336);
}

}  // namespace
}  // namespace directed
