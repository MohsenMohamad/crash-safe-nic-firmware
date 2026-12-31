// save() and restore() of a machine.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "interface/firmware_port.h"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/settings.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/guest.hpp"
#include "model/tests/recording.hpp"
#include "model/tests/stand_in.h"
#include "model/tests/traffic.hpp"

namespace nic {
namespace {

constexpr std::uint32_t kQueues = 5;
constexpr std::uint16_t kEntries = 8;
constexpr std::uint64_t kBuffers = GuestRam::BASE + 0x10000;
constexpr std::uint64_t kStepNs = 10'000;

/// Calls the test after the next access.
class AfterAccess final : public Scheduler {
  public:
    void before(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept override {}
    void after(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept override {
        if (action) {
            std::exchange(action, nullptr)();
        }
    }
    std::function<void()> action;
};

stand_in_step command(std::uint32_t queue, std::uint32_t code) {
    return {.address = queue_at(queue, REG_Q_CMD), .value = code, .write = true};
}
stand_in_step table(std::uint32_t code) {
    return {.address = at(REG_TBL_CTL), .value = code, .write = true};
}
stand_in_step limit(std::uint32_t queue, std::uint32_t word, std::uint32_t value) {
    return {.address = setting(SET_COALESCING + (queue * SET_COALESCING_STRIDE) + word),
            .value = value,
            .write = true};
}

class SnapshotTest : public testing::Test {
  public:
    using Steps = std::vector<stand_in_step>;

    SnapshotTest() {
        stand_in_play({}, {});  // Nothing of the test before.
        latencies_.set(3, DmaStep::data, kStuck);
        latencies_.set(4, DmaStep::element, 30'000);
        machine_ = power_on();
        machine_->set_memory(std::array{ram_.region()});
        for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
            DriverRing ring{ram_, GuestRam::BASE + (queue * DriverRing::BYTES), kEntries};
            const std::uint64_t place = kBuffers + (std::uint64_t{queue} * 0x1000);
            const bool receives = queue == 0 || queue == 2;
            ring.describe(
                0,
                {.address = place, .length = 1'000, .flags = receives ? kWrite : kNext, .next = 1});
            ring.describe(1, {.address = place + 0x800, .length = 1, .flags = kWrite});
            for (int chain = 0; chain < 6; ++chain) {
                ring.offer(0);
            }
            machine_->set_ring(queue, ring.setup());
            machine_->set_host_enable(queue, true);
        }
        machine_->set_driver_ok(0);
        // Some arrive after the last snapshot.
        for (std::uint64_t frame = 0; frame < 20; ++frame) {
            static_cast<void>(
                machine_->receive(to_address(kFactoryMac), 20'000 + (frame * 7'777), 5'000));
        }
        static_cast<void>(recording_.take());
    }

    [[nodiscard]] std::unique_ptr<Machine> power_on() {
        PowerOn options;
        options.timing = &latencies_;
        options.wire = &cable_;
        recording_.restart();
        return make_machine(Profile::small, options, recording_, scheduler_);
    }

    /// One pass of the firmware with these accesses. It ends in a wait.
    void pass(Steps accesses) {
        accesses.insert(accesses.begin(),
                        {{.address = at(REG_EV_PENDING), .value = 0xFF, .write = true},
                         {.address = at(REG_QUEUE_PENDING), .value = 0x1F, .write = true},
                         {.address = at(REG_WDOG_FEED), .value = 1, .write = true}});
        accesses_ = std::move(accesses);
        stand_in_play({.steps = nullptr, .count = 0, .handled = false},
                      {.steps = accesses_.data(), .count = accesses_.size(), .handled = false});
        machine_->raise_event(EVENT_MBOX);
        machine_->run_pass();
    }

    /// The step `number` of a run in which everything is in motion.
    void step(std::size_t number) {
        // The firmware also remembers what it has done.
        ++*static_cast<std::uint8_t*>(firmware_state().data);
        switch (number) {
            case 0:
                pass({table(1), limit(0, SET_MAX_PACKETS, 4), limit(0, SET_MAX_USECS, 20),
                      limit(1, SET_MAX_PACKETS, 9), limit(1, SET_MAX_USECS, 25), table(2)});
                break;
            case 1: {
                Steps start;
                for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
                    start.push_back(
                        {.address = queue_at(queue, REG_Q_RATE), .value = 200'000, .write = true});
                    start.push_back(command(queue, kStartCommand));
                }
                pass(start);
                break;
            }
            case 3:
                pass({command(3, kAbort), command(1, kStop), table(1)});
                break;
            case 5:
                pass({command(3, kForce), command(3, kResume), table(2)});
                break;
            case 7:
                machine_->finish_dma(3, DmaStep::data);
                machine_->set_link(false, 0);
                pass({command(1, kResume),
                      {.address = at(REG_CC_DONE), .value = 1, .write = true},
                      {.address = at(REG_HOST_STATUS), .value = 1, .write = true}});
                break;
            case 9:
                machine_->request_reset();
                machine_->restart_cpu(3);
                pass({command(0, kStop), command(2, kAbort)});
                break;
            default:
                pass({});
                break;
        }
        machine_->run_until((number + 1) * kStepNs);
        if (number == 3) {
            machine_->expire_coalescing(0);  // Not applied yet at the next snapshot.
        }
        Entries entries = recording_.take();
        run_.insert(run_.end(), entries.begin(), entries.end());
    }

    /// Everything at the end that the record may not show.
    [[nodiscard]] std::vector<std::uint32_t> registers() const {
        std::vector<std::uint32_t> values{*static_cast<std::uint8_t*>(firmware_state().data)};
        for (std::uint32_t offset = 0; offset <= 0x53C; offset += 4) {
            values.push_back(machine_->peek(offset));
        }
        return values;
    }

    GuestRam ram_;
    Latencies latencies_;  // Never changes during a run.
    Cable cable_;
    Recording recording_;
    AfterAccess scheduler_;
    std::vector<stand_in_step> accesses_;
    std::unique_ptr<Machine> machine_;
    Entries run_;
};

/// From each snapshot the machine goes on as it did before, in any order and more than once.
TEST_F(SnapshotTest, GoesOnLikeTheOriginal) {
    struct Point {
        std::unique_ptr<Snapshot> snapshot;
        std::vector<std::uint8_t> memory;  ///< The caller's part.
        std::uint64_t time_ns = 0;
        std::size_t entries = 0;
        std::size_t frames = 0;
    };
    constexpr std::size_t kSteps = 14;
    std::vector<Point> points;
    for (std::size_t number = 0; number < kSteps; ++number) {
        points.push_back({.snapshot = std::as_const(*machine_).save(),
                          .memory = ram_.read(GuestRam::BASE, GuestRam::SIZE),
                          .time_ns = machine_->now_ns(),
                          .entries = run_.size(),
                          .frames = cable_.frames.size()});
        step(number);
    }
    const Entries run = std::exchange(run_, {});
    EXPECT_FALSE(has_fault(run));
    for (const Observed kind : {Observed::frame_sent, Observed::notify, Observed::discard,
                                Observed::classify_end, Observed::cpu_start}) {
        EXPECT_TRUE(std::ranges::contains(run, kind, &Entry::kind)) << name(kind);
    }
    const std::vector<std::uint32_t> last = registers();
    const std::vector<std::uint8_t> memory = ram_.read(GuestRam::BASE, GuestRam::SIZE);
    const std::vector<Cable::Sent> frames = cable_.frames;

    for (const std::size_t begin :
         {5U, 13U, 0U, 1U, 2U, 3U, 4U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 5U}) {
        const Point& point = points.at(begin);
        machine_->restore(*point.snapshot);
        ram_.write(GuestRam::BASE, point.memory);
        EXPECT_EQ(machine_->now_ns(), point.time_ns);
        // The numbers go on, which the recording checks, and the time goes back.
        recording_.restart(recording_.next_number(), point.time_ns);
        cable_.frames.clear();
        run_.clear();
        for (std::size_t number = begin; number < kSteps; ++number) {
            step(number);
        }
        EXPECT_TRUE(std::ranges::equal(run_, std::span{run}.subspan(point.entries))) << begin;
        EXPECT_TRUE(std::ranges::equal(cable_.frames, std::span{frames}.subspan(point.frames)));
        EXPECT_EQ(registers(), last) << begin;
        EXPECT_EQ(ram_.read(GuestRam::BASE, GuestRam::SIZE), memory) << begin;
    }
}

/// Every byte of the firmware state comes back, and save() leaves no entry.
TEST_F(SnapshotTest, StateOfTheFirmware) {
    step(0);
    const firmware_memory memory = firmware_state();
    const std::span bytes{static_cast<std::uint8_t*>(memory.data), memory.size};
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        bytes[i] = static_cast<std::uint8_t>(i + 1);
    }
    const auto snapshot = machine_->save();
    std::ranges::fill(bytes, std::uint8_t{0xFF});
    machine_->restore(*snapshot);
    EXPECT_EQ(recording_.take(), Entries{});
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        EXPECT_EQ(bytes[i], static_cast<std::uint8_t>(i + 1));
    }
}

/// A snapshot of another machine changes nothing, also of one that is gone.
TEST_F(SnapshotTest, OfAnotherMachine) {
    class Foreign final : public Snapshot {};
    const auto snapshot = machine_->save();
    machine_.reset();
    static_cast<void>(recording_.take());
    machine_ = power_on();
    machine_->run_pass();
    pass({});
    static_cast<void>(recording_.take());
    machine_->restore(*snapshot);
    machine_->restore(Foreign{});
    const std::uint64_t time = machine_->now_ns();
    EXPECT_EQ(recording_.take(), (Entries{fault(time), fault(time)}));
    EXPECT_EQ(machine_->peek(REG_HOST_STATE), 0);
}

/// Neither is possible while the firmware runs. The machine goes on as if nothing had been.
TEST_F(SnapshotTest, InsideAPass) {
    step(0);
    static_cast<void>(recording_.take());
    const auto before = machine_->save();
    std::unique_ptr<Snapshot> inside;
    scheduler_.action = [&] {
        inside = machine_->save();
        machine_->restore(*before);
    };
    pass({});
    const Entries entries = recording_.take();
    EXPECT_EQ(std::ranges::count(entries, Observed::fault, &Entry::kind), 2);
    EXPECT_EQ(entries.back().kind, Observed::wait_begin);
    machine_->restore(*inside);
    EXPECT_TRUE(has_fault(recording_.take()));
    machine_->restore(*before);
    EXPECT_FALSE(has_fault(recording_.take()));
}

/// The end of the record stays its end.
TEST_F(SnapshotTest, AfterTheEnd) {
    const auto snapshot = machine_->save();
    static_cast<void>(recording_.take());
    machine_->close();
    machine_->restore(*snapshot);
    static_cast<void>(machine_->save());
    machine_->raise_event(EVENT_MBOX);
    const Entries entries = recording_.take();
    ASSERT_EQ(entries.size(), 4);
    EXPECT_EQ(std::ranges::count(entries, Observed::fault, &Entry::kind), 3);
}

}  // namespace
}  // namespace nic
