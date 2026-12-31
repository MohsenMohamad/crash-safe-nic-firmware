// The process adapter/nic_device under a front-end that the test plays, with its clock.

#include "adapter/nic_device.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "adapter/checksum.hpp"
#include "adapter/vhost_message.hpp"
#include "adapter/virtio.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"
#include "model/tests/front_end.hpp"
#include "model/tests/guest.hpp"
#include "model/tests/recording.hpp"

namespace nic {
namespace {

constexpr std::uint64_t kMs = 1'000'000;
constexpr std::uint64_t kGuest = 0x40000000;
constexpr std::uint64_t kUser = 0x7F0000000000;
constexpr std::size_t kMemory = 0x40000;
constexpr std::uint64_t kBuffers = 0x20000;  // Behind the rings.
constexpr std::uint32_t kHeader = sizeof(virtio::NetHeader);

// Q_STATE.
constexpr std::uint32_t kDisabled = 0;
constexpr std::uint32_t kRun = 1;
constexpr std::uint32_t kHalted = 4;

constexpr std::uint64_t kFeatures = 0x1020000100CF0020;  // HIF-01.
constexpr std::uint64_t kProtocol = std::uint64_t{1} << 30U;

/// Passes everything on and keeps it.
class Tee final : public Observer {
  public:
    explicit Tee(Observer& other) : other_{&other} {}
    void observe(const Observation& entry) noexcept override {
        entries_.push_back({.time_ns = entry.time_ns,
                            .kind = entry.kind,
                            .address = entry.address,
                            .value = entry.value,
                            .guest = entry.guest});
        other_->observe(entry);
    }
    [[nodiscard]] const Entries& entries() const { return entries_; }

  private:
    Observer* other_;
    Entries entries_;
};

class Nothing final : public Scheduler {
  public:
    void before(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept override {}
    void after(const Access& /*access*/, Stimulus& /*stimulus*/) noexcept override {}
};

/// An echo request to the peer, of 98 bytes.
Bytes ping(std::uint8_t sequence) {
    constexpr std::size_t kSize = 98;
    constexpr std::array<std::uint8_t, 42>
        kStart{0x02, 0x4e, 0x49, 0x43, 0xff, 0x02, 0x02, 0x4e, 0x49, 0x43,
               0x00, 0x01, 0x08, 0x00,  // To the peer.
               0x45, 0,    0,    0,    0,    1,    0,    0,    64,   1,
               0,    0,    10,   0,    0,    1,    10,   0,    0,    2,  // IPv4 with ICMP.
               8,    0,    0,    0,    0x12, 0x34, 0,    0};
    Bytes frame(kSize);
    std::ranges::copy(kStart, frame.begin());
    frame.at(41) = sequence;
    const auto put = [&](std::size_t offset, std::size_t value) {
        frame.at(offset) = static_cast<std::uint8_t>(value >> 8U);
        frame.at(offset + 1) = static_cast<std::uint8_t>(value);
    };
    put(16, kSize - 14);
    put(24, internet_checksum(std::span{frame}.subspan(14, 20)));
    put(36, internet_checksum(std::span{frame}.subspan(34)));
    return frame;
}

class Process : public testing::Test {
  public:
    explicit Process(Capture* capture = nullptr)
        : device_{[this](const PowerOn& options, Observer& observer) {
                      tee_ = std::make_unique<Tee>(observer);
                      auto machine = make_machine(Profile::primary, options, *tee_, scheduler_);
                      machine_ = machine.get();
                      return machine;
                  },
                  [this](std::string_view line) { lines_.emplace_back(line); }, now_, capture} {
        for (std::uint32_t queue = 0; queue < kQueueCount; ++queue) {
            rings_.push_back(std::make_unique<DriverRing>(
                ram_, kGuest + (queue * DriverRing::BYTES), std::uint16_t{256}));
        }
    }

    /// Lets the process run as long as nothing else happens.
    void run(std::uint64_t time_ns) {
        const std::uint64_t end = now_ + time_ns;
        while (now_ < end) {
            serve();
            now_ = std::clamp(device_.wake_ns(), now_ + 1, end);
        }
        serve();
    }
    /// One round of the loop of the process.
    void serve() {
        device_.advance(now_);
        for (const pollfd& wanted : device_.waits()) {
            pollfd entry = wanted;
            if (::poll(&entry, 1, 0) == 1) {
                device_.on_ready(entry.fd);
            }
        }
        device_.advance(now_);
    }
    void send(Request request, const Bytes& payload = {}, std::span<const int> files = {}) {
        front_end_.send(request, payload, files);
        serve();
    }
    [[nodiscard]] std::vector<std::string> take_lines() { return std::exchange(lines_, {}); }

    void connect() {
        device_.advance(now_);
        device_.connect(front_end_.take_other_end());
        serve();
    }
    void send_memory(const SharedMemory& memory) {
        send(Request::set_mem_table,
             FrontEnd::payload(std::uint32_t{1}, std::uint32_t{0}, kGuest,
                               std::uint64_t{memory.bytes().size()}, kUser, std::uint64_t{0}),
             std::array{memory.file()});
    }
    void send_state(Request request, std::uint32_t queue, std::uint32_t value) {
        send(request, FrontEnd::payload(queue, value));
    }
    void send_ring(std::uint32_t queue, std::uint32_t base) {
        const RingSetup& ring = rings_.at(queue)->setup();
        send_state(Request::set_vring_num, queue, ring.size);
        send_state(Request::set_vring_base, queue, base);
        send_addresses(queue);
        send_kick(queue);
    }
    void send_addresses(std::uint32_t queue) {
        const RingSetup& ring = rings_.at(queue)->setup();
        constexpr std::uint64_t kShift = kUser - kGuest;
        send(Request::set_vring_addr,
             FrontEnd::payload(queue, std::uint32_t{0}, ring.descriptors + kShift,
                               ring.used + kShift, ring.available + kShift, std::uint64_t{0}));
    }
    void send_kick(std::uint32_t queue) {
        send(Request::set_vring_kick, FrontEnd::payload(std::uint64_t{queue}),
             std::array{kicks_.at(queue).file()});
    }
    void send_call(std::uint32_t queue) {
        send(Request::set_vring_call, FrontEnd::payload(std::uint64_t{queue}),
             std::array{calls_.at(queue).file()});
    }
    /// The messages of QEMU 10.2 up to the driver being ready.
    void start() {
        connect();
        send(Request::set_features, FrontEnd::payload(kFeatures | kProtocol));
        start_rings();
    }
    void start_rings() {
        send_memory(memory_);
        for (std::uint32_t queue = 0; queue < kQueueCount; ++queue) {
            send_ring(queue, 0);
        }
        for (std::uint32_t queue = 0; queue < kQueueCount; ++queue) {
            send_state(Request::set_vring_enable, queue, 1);
        }
        for (std::uint32_t queue = 0; queue < kQueueCount; ++queue) {
            send_call(queue);
            EXPECT_EQ(calls_.at(queue).take(), 1);  // VHU-09.
        }
        run(kMs);
        for (std::uint32_t queue = 0; queue < kQueueCount; ++queue) {
            EXPECT_EQ(state(queue), kRun);
        }
    }
    /// Leaves the machine ahead of the clock by one pass. So it does nothing until run().
    void hold() {
        machine_->raise_event(EVENT_MBOX);
        serve();
    }
    /// The messages of QEMU 10.2 for a queue that stops. Returns the index of the reply.
    std::uint32_t stop(std::uint32_t queue) {
        send_state(Request::set_vring_enable, queue, 0);
        send_state(Request::get_vring_base, queue, 0);
        run(kMs);
        const Bytes reply = front_end_.reply(Request::get_vring_base).value_or(Bytes(8, 0xFF));
        EXPECT_EQ(reply.at(0), queue);
        return reply.at(4) | (std::uint32_t{reply.at(5)} << 8U);
    }

    [[nodiscard]] std::uint32_t state(std::uint32_t queue) const {
        return machine_->peek(queue_at(queue, REG_Q_STATE) - REGISTER_BASE);
    }
    [[nodiscard]] std::uint64_t place(std::uint64_t bytes) {
        return std::exchange(next_, next_ + bytes);
    }
    /// Offers a frame and rings the doorbell.
    void transmit(std::uint32_t queue, const Bytes& frame) {
        const std::uint64_t address = place(kHeader + frame.size());
        ram_.write(address + kHeader, frame);
        DriverRing& ring = *rings_.at(queue);
        ring.describe(
            0, {.address = address, .length = static_cast<std::uint32_t>(kHeader + frame.size())});
        ring.offer(0);
        kicks_.at(queue).raise();
    }
    [[nodiscard]] std::uint64_t offer_buffer() {
        const std::uint64_t address = place(1'600);
        rings_.at(0)->describe(0, {.address = address, .length = 1'600, .flags = kWrite});
        rings_.at(0)->offer(0);
        kicks_.at(0).raise();
        return address;
    }
    /// Returns the address of the status byte.
    std::uint64_t command(const Bytes& bytes) {
        const std::uint64_t address = place(bytes.size() + 1);
        ram_.write(address, bytes);
        ram_.store<std::uint8_t>(address + bytes.size(), 0xEE);
        DriverRing& ring = *rings_.at(kControlQueue);
        ring.describe(0, {.address = address,
                          .length = static_cast<std::uint32_t>(bytes.size()),
                          .flags = kNext,
                          .next = 1});
        ring.describe(1, {.address = address + bytes.size(), .length = 1, .flags = kWrite});
        ring.offer(0);
        kicks_.at(kControlQueue).raise();
        return address + bytes.size();
    }

    SharedMemory memory_{kMemory};
    GuestRam ram_{kGuest, memory_.bytes()};
    std::vector<std::unique_ptr<DriverRing>> rings_;
    std::array<Signal, kQueueCount> kicks_;
    std::array<Signal, kQueueCount> calls_;
    std::uint64_t next_ = kGuest + kBuffers;
    FrontEnd front_end_;

    std::uint64_t now_ = 1'000 * kMs;
    std::vector<std::string> lines_;
    Nothing scheduler_;
    std::unique_ptr<Tee> tee_;
    Machine* machine_ = nullptr;
    NicDevice device_;
};

using Lines = std::vector<std::string>;

/// VHU-02.
TEST_F(Process, WaitsForTheFirmware) {
    device_.connect(front_end_.take_other_end());
    EXPECT_TRUE(device_.waits().empty());
    device_.advance(now_);  // No time has passed, but the start sequence is due.
    EXPECT_EQ(device_.waits().size(), 1);
    EXPECT_EQ(take_lines(), Lines{R"({"event":"connected"})"});
}

TEST_F(Process, AnswersQuestions) {
    connect();
    run(kMs);  // The firmware shows the link.
    send(Request::get_features);
    EXPECT_EQ(front_end_.reply(Request::get_features), FrontEnd::payload(kFeatures | kProtocol));
    send(Request::get_protocol_features);  // VHU-01.
    EXPECT_EQ(front_end_.reply(Request::get_protocol_features),
              FrontEnd::payload(std::uint64_t{0x229}));
    send(Request::get_queue_num);
    EXPECT_EQ(front_end_.reply(Request::get_queue_num), FrontEnd::payload(std::uint64_t{9}));
    send(Request::get_config,
         joined(FrontEnd::payload(std::uint32_t{0}, std::uint32_t{24}, std::uint32_t{0}),
                Bytes(24)));
    EXPECT_EQ(front_end_.reply(Request::get_config),
              joined(FrontEnd::payload(std::uint32_t{0}, std::uint32_t{24}, std::uint32_t{0}),
                     {0x02, 0x4e, 0x49, 0x43, 0,    1,  1,   0, 4,    0, 0, 0,
                      0xff, 0xff, 0xff, 0xff, 0xff, 40, 128, 0, 0x3f, 0, 0, 0}));
    // An answer of its own only for a request that wants one.
    front_end_.send_bytes(FrontEnd::message(Request::set_owner, {}));
    serve();
    EXPECT_FALSE(front_end_.reply(Request::set_owner));
    front_end_.send_bytes(
        FrontEnd::message(Request::set_owner, {}, FrontEnd::VERSION | FrontEnd::NEEDS_REPLY));
    serve();
    EXPECT_EQ(front_end_.reply(Request::set_owner), FrontEnd::payload(std::uint64_t{0}));
}

TEST_F(Process, StartOfAGuest) {
    start();
    EXPECT_EQ(take_lines(), (Lines{R"({"event":"connected"})",
                                   std::format(R"({{"event":"features","value":{}}})", kFeatures),
                                   R"({"event":"control_queue_base","value":0})",
                                   R"({"event":"driver_ready"})"}));
    // VHU-05: the reset comes before DRIVER_OK.
    Entries host = tee_->entries();
    std::erase_if(host, [](const Entry& entry) {
        return entry.address != at(REG_HOST_STATE) || entry.kind != Observed::level;
    });
    ASSERT_EQ(host.size(), 2);
    EXPECT_EQ(host.front().value, 1);
    EXPECT_EQ(host.back().value, 2);
    EXPECT_EQ(machine_->peek(REG_FEAT_DRIVER_LOW), kFeatures & 0xFFFFFFFF);
    EXPECT_FALSE(has_fault(tee_->entries()));
}

/// VHU-05: any other base is a guest that goes on.
TEST_F(Process, OtherBaseRequestsNoReset) {
    connect();
    send_memory(memory_);
    send_state(Request::set_vring_base, kControlQueue, 1);
    run(kMs);
    EXPECT_FALSE(std::ranges::contains(tee_->entries(), Observed::level, [](const Entry& entry) {
        return entry.address == at(REG_HOST_STATE) ? entry.kind : Observed::closed;
    }));
}

/// VHU-03.
TEST_F(Process, QueueNeedsKickAndEnable) {
    connect();
    send_memory(memory_);
    const auto on = [this] { return machine_->peek(queue_at(2, REG_Q_HOST) - REGISTER_BASE); };
    send_ring(2, 0);
    EXPECT_EQ(on(), 0);
    send_state(Request::set_vring_enable, 2, 1);
    EXPECT_EQ(on(), 1);
    send_state(Request::set_vring_enable, 2, 0);
    EXPECT_EQ(on(), 0);
    send_state(Request::set_vring_enable, 2, 1);
    send_state(Request::get_vring_base, 2, 0);
    EXPECT_EQ(on(), 0);
    send_kick(2);
    EXPECT_EQ(on(), 1);
    EXPECT_FALSE(has_fault(tee_->entries()));
}

/// VHU-09 is for queues that are on.
TEST_F(Process, CallDescriptorBeforeTheStart) {
    connect();
    send_memory(memory_);
    send_call(1);
    EXPECT_EQ(calls_.at(1).take(), 0);
    send_ring(1, 0);
    send_state(Request::set_vring_enable, 1, 1);
    EXPECT_EQ(calls_.at(1).take(), 0);
    send_call(1);
    EXPECT_EQ(calls_.at(1).take(), 1);
}

TEST_F(Process, PingIsAnswered) {
    start();
    static_cast<void>(take_lines());
    const std::uint64_t buffer = offer_buffer();
    transmit(1, ping(7));
    run(kMs);
    EXPECT_EQ(rings_.at(1)->used_index(), 1);
    EXPECT_EQ(rings_.at(0)->used_index(), 1);
    EXPECT_EQ(rings_.at(0)->used(0).length, kHeader + 98);
    EXPECT_EQ(calls_.at(0).take(), 1);
    EXPECT_EQ(calls_.at(1).take(), 1);
    EXPECT_EQ(ram_.read(buffer, 18),
              (Bytes{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0x02, 0x4e, 0x49, 0x43, 0, 1}));
    transmit(1, ping(8));  // Nobody has offered another buffer.
    run(kMs);
    EXPECT_EQ(
        take_lines(),
        (Lines{R"({"event":"echo_request","identifier":4660,"sequence":7,"delivered":true})",
               R"({"event":"echo_request","identifier":4660,"sequence":8,"delivered":false})"}));
    device_.finish();
    const Lines last = take_lines();
    ASSERT_EQ(last.size(), kQueueCount);
    EXPECT_EQ(last.at(0), R"({"event":"queue","queue":0,"fetched":1,"returned":1,"discarded":0})");
    EXPECT_EQ(last.at(1), R"({"event":"queue","queue":1,"fetched":2,"returned":2,"discarded":0})");
    EXPECT_EQ(last.at(8), R"({"event":"queue","queue":8,"fetched":0,"returned":0,"discarded":0})");
}

TEST_F(Process, CommandsWithTheirStatus) {
    start();
    static_cast<void>(take_lines());
    const std::uint64_t status = command({1, 1, 0x52, 0x54, 0, 0x12, 0x34, 0x56});
    run(kMs);
    EXPECT_EQ(ram_.load<std::uint8_t>(status), 0);
    static_cast<void>(command({7, 2}));
    run(kMs);
    EXPECT_EQ(
        take_lines(),
        (Lines{
            R"({"event":"control","class":1,"command":1,"length":6,"data":"525400123456","status":0})",
            R"({"event":"control","class":7,"command":2,"length":0,"data":"","status":1})"}));
    EXPECT_EQ(calls_.at(kControlQueue).take(), 2);
}

TEST_F(Process, FramesOfIllegalLength) {
    start();
    static_cast<void>(take_lines());
    transmit(1, Bytes(1'518));
    run(kMs);
    transmit(1, Bytes(13));
    run(kMs);
    EXPECT_EQ(take_lines(), Lines{});
    transmit(1, Bytes(1'519));
    run(kMs);
    EXPECT_EQ(take_lines(), Lines{R"({"event":"frame_too_long"})"});
}

TEST_F(Process, BadRing) {
    start();
    static_cast<void>(take_lines());
    rings_.at(3)->offer(256);
    kicks_.at(3).raise();
    run(kMs);
    EXPECT_EQ(take_lines(), Lines{R"({"event":"ring_error","queue":3,"cause":"2"})"});
}

TEST_F(Process, RingOutsideGuestMemory) {
    connect();
    send_memory(memory_);
    const RingSetup ring = rings_.at(4)->setup();
    send_state(Request::set_vring_num, 4, 256);
    constexpr std::uint64_t kLast = kUser + kMemory - 0x1000;  // Exactly room for the descriptors.
    const auto send_descriptors = [&](std::uint64_t address) {
        send(Request::set_vring_addr,
             FrontEnd::payload(std::uint32_t{4}, std::uint32_t{0}, address,
                               ring.used - kGuest + kUser, ring.available - kGuest + kUser,
                               std::uint64_t{0}));
        send_state(Request::set_vring_enable, 4, 1);
    };
    send_kick(4);
    static_cast<void>(take_lines());
    send_descriptors(kLast + 16);
    EXPECT_EQ(take_lines(),
              Lines{R"({"event":"ring_error","queue":4,"cause":"ring outside guest memory"})"});
    send_descriptors(kLast);
    EXPECT_EQ(take_lines(), Lines{});
    EXPECT_EQ(machine_->peek(queue_at(4, REG_Q_HOST) - REGISTER_BASE), 1);
    EXPECT_FALSE(has_fault(tee_->entries()));
}

/// VHU-04
TEST_F(Process, BaseOfAQueueThatNeverRan) {
    connect();
    send_memory(memory_);
    send_ring(5, 77);
    send_state(Request::get_vring_base, 5, 0);
    EXPECT_EQ(front_end_.reply(Request::get_vring_base),
              FrontEnd::payload(std::uint32_t{5}, std::uint32_t{77}));
    // Also after it was on, as long as it has not run.
    send_kick(5);
    send_state(Request::set_vring_enable, 5, 1);
    send_state(Request::get_vring_base, 5, 0);
    EXPECT_EQ(front_end_.reply(Request::get_vring_base),
              FrontEnd::payload(std::uint32_t{5}, std::uint32_t{77}));
    send_state(Request::set_vring_base, 5, 90);
    send_state(Request::get_vring_base, 5, 0);
    EXPECT_EQ(front_end_.reply(Request::get_vring_base),
              FrontEnd::payload(std::uint32_t{5}, std::uint32_t{90}));
}

/// The reply waits for the queue, and so does every later message.
TEST_F(Process, StopOfAQueueThatRuns) {
    start();
    hold();
    transmit(1, ping(1));
    serve();
    send_state(Request::set_vring_enable, 1, 0);
    send_state(Request::get_vring_base, 1, 0);
    send(Request::get_queue_num);
    EXPECT_EQ(state(1), kRun);
    EXPECT_FALSE(front_end_.reply(Request::get_vring_base));
    run(kMs);
    EXPECT_EQ(state(1), kHalted);
    EXPECT_EQ(front_end_.reply(Request::get_vring_base),
              FrontEnd::payload(std::uint32_t{1}, std::uint32_t{1}));
    EXPECT_TRUE(front_end_.reply(Request::get_queue_num));
    EXPECT_EQ(rings_.at(1)->used_index(), 1);
}

TEST_F(Process, EndOfTheConnectionWhileAQueueStops) {
    start();
    static_cast<void>(take_lines());
    hold();
    send_state(Request::get_vring_base, 1, 0);
    EXPECT_EQ(state(1), kRun);
    front_end_.close();
    serve();
    EXPECT_EQ(take_lines(), Lines{R"({"event":"disconnect","reason":"closed"})"});
}

/// The messages of a guest that is paused: the queues go on, without a reset.
TEST_F(Process, PauseOfAGuest) {
    start();
    transmit(1, ping(1));
    run(kMs);
    static_cast<void>(take_lines());
    for (std::uint32_t queue = 0; queue < kQueueCount; ++queue) {
        EXPECT_EQ(stop(queue), queue == 1 ? 1 : 0);
    }
    transmit(1, ping(2));  // Nobody listens to this kick.
    run(kMs);
    EXPECT_EQ(rings_.at(1)->used_index(), 1);
    for (std::uint32_t queue = 0; queue < kControlQueue; ++queue) {
        send_ring(queue, queue == 1 ? 1 : 0);
        send_state(Request::set_vring_enable, queue, 1);
    }
    run(kMs);
    EXPECT_EQ(rings_.at(1)->used_index(), 2);
    EXPECT_EQ(state(kControlQueue), kHalted);
    EXPECT_EQ(
        take_lines(),
        Lines{R"({"event":"echo_request","identifier":4660,"sequence":2,"delivered":false})"});
    EXPECT_FALSE(has_fault(tee_->entries()));
}

/// The messages of a driver that is loaded again: a reset, and every ring from 0.
TEST_F(Process, ReloadOfTheDriver) {
    start();
    for (std::uint8_t number = 0; number < 3; ++number) {
        transmit(1, ping(number));
        run(kMs);
        static_cast<void>(command({4, 0, 1, 0}));
        run(kMs);
    }
    for (std::uint32_t queue = 0; queue < kQueueCount; ++queue) {
        EXPECT_EQ(stop(queue), queue == 1 || queue == kControlQueue ? 3 : 0);
        rings_.at(queue) = std::make_unique<DriverRing>(ram_, kGuest + (queue * DriverRing::BYTES),
                                                        std::uint16_t{256});
        static_cast<void>(calls_.at(queue).take());
    }
    static_cast<void>(take_lines());
    start_rings();
    transmit(1, ping(7));
    static_cast<void>(command({4, 0, 1, 0}));
    run(kMs);
    EXPECT_EQ(rings_.at(1)->used_index(), 1);
    EXPECT_EQ(
        take_lines(),
        (Lines{
            R"({"event":"control_queue_base","value":0})", R"({"event":"driver_ready"})",
            R"({"event":"echo_request","identifier":4660,"sequence":7,"delivered":false})",
            R"({"event":"control","class":4,"command":0,"length":2,"data":"0100","status":0})"}));
    device_.finish();
    EXPECT_EQ(take_lines().at(1),
              R"({"event":"queue","queue":1,"fetched":4,"returned":4,"discarded":0})");
    EXPECT_FALSE(has_fault(tee_->entries()));
}

/// VHU-04: a new base is the answer until the queue runs, also if the device has the ring.
TEST_F(Process, BaseOfAHaltedQueue) {
    start();
    transmit(1, ping(1));
    run(kMs);
    EXPECT_EQ(stop(1), 1);
    EXPECT_EQ(stop(1), 1);
    hold();
    send_ring(1, 90);
    send_state(Request::set_vring_enable, 1, 1);
    EXPECT_EQ(machine_->peek(queue_at(1, REG_Q_HOST) - REGISTER_BASE), 1);
    EXPECT_EQ(state(1), kHalted);  // No time has passed for the firmware.
    EXPECT_EQ(stop(1), 90);
    // Once it has run, the index of the device counts. RESUME has not used the base.
    send_kick(1);
    send_state(Request::set_vring_enable, 1, 1);
    run(kMs);
    EXPECT_EQ(state(1), kRun);
    EXPECT_EQ(stop(1), 1);
}

/// A new place of the ring does not change the base that START takes after a reset.
TEST_F(Process, NewAddressKeepsTheBase) {
    start();
    transmit(3, ping(1));
    run(kMs);
    EXPECT_EQ(stop(3), 1);
    rings_.at(3) =
        std::make_unique<DriverRing>(ram_, kGuest + (9 * DriverRing::BYTES), std::uint16_t{256});
    send_addresses(3);
    send_kick(3);
    send_state(Request::set_vring_enable, 3, 1);
    machine_->request_reset();
    run(kMs);
    EXPECT_EQ(state(3), kRun);
    EXPECT_EQ(machine_->next_fetch(3), 0);
}

/// A reset gives up the chain in flight, and START fetches it again.
TEST_F(Process, DiscardedChain) {
    start();
    EXPECT_EQ(stop(kControlQueue), 0);
    static_cast<void>(take_lines());
    hold();
    transmit(1, ping(1));
    serve();
    send_state(Request::set_vring_base, kControlQueue, 0);
    run(kMs);
    EXPECT_EQ(state(1), kDisabled);
    EXPECT_EQ(rings_.at(1)->used_index(), 0);
    send_kick(kControlQueue);
    send_state(Request::set_vring_enable, kControlQueue, 1);
    run(kMs);
    EXPECT_EQ(rings_.at(1)->used_index(), 1);
    device_.finish();
    EXPECT_TRUE(std::ranges::contains(
        take_lines(), R"({"event":"queue","queue":1,"fetched":2,"returned":1,"discarded":1})"));
    EXPECT_FALSE(has_fault(tee_->entries()));
}

/// VHU-10.
TEST_F(Process, ChainsKeepTheirMemory) {
    start();
    const SharedMemory other{kMemory};
    transmit(1, ping(1));
    serve();
    EXPECT_EQ(machine_->peek(queue_at(1, REG_Q_INFLIGHT) - REGISTER_BASE), 1);
    send_memory(other);
    run(kMs);
    EXPECT_EQ(rings_.at(1)->used_index(), 1);
    // The rings of `other` are empty, so nothing is fetched there.
    kicks_.at(1).raise();
    run(kMs);
    EXPECT_FALSE(has_fault(tee_->entries()));
}

TEST_F(Process, EndOfTheConnection) {
    start();
    static_cast<void>(take_lines());
    front_end_.close();
    run(kMs);
    EXPECT_EQ(take_lines(), Lines{R"({"event":"disconnect","reason":"closed"})"});
    EXPECT_TRUE(device_.waits().empty());
    for (std::uint32_t queue = 0; queue < kQueueCount; ++queue) {
        EXPECT_EQ(machine_->peek(queue_at(queue, REG_Q_HOST) - REGISTER_BASE), 0);
        EXPECT_EQ(state(queue), kHalted);
    }
    run(300 * kMs);  // The firmware goes on and feeds its watchdog.
    EXPECT_EQ(machine_->peek(REG_BOOT_COUNT), 1);
}

TEST_F(Process, ProtocolErrorsEndTheConnection) {
    connect();
    static_cast<void>(take_lines());
    send(Request::set_features, FrontEnd::payload(kFeatures | kProtocol | 1U));
    EXPECT_EQ(take_lines(),
              Lines{R"({"event":"disconnect","reason":"feature that was not offered"})"});
}

TEST_F(Process, RunningRingDoesNotChange) {
    start();
    static_cast<void>(take_lines());
    send_state(Request::set_vring_base, 1, 0);
    EXPECT_EQ(
        take_lines(),
        Lines{R"({"event":"disconnect","reason":"size or index of a running ring changed"})"});
}

TEST_F(Process, LagIsCut) {
    start();
    static_cast<void>(take_lines());
    now_ += 100 * kMs;
    serve();
    EXPECT_EQ(take_lines(), Lines{});
    run(0);
    now_ += 300 * kMs;
    device_.advance(now_);
    const Lines lines = take_lines();
    ASSERT_EQ(lines.size(), 1);
    EXPECT_TRUE(lines.front().starts_with(R"({"event":"clock_cut","ns":)"));
}

/// What a capture is asked to write.
class Frames final : public Capture {
  public:
    struct Frame {
        std::uint64_t time_ns = 0;
        Observed kind = Observed::closed;  ///< frame_sent or classify_begin.
        std::size_t bytes = 0;
        bool operator==(const Frame&) const = default;
    };

    void received(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept override {
        add(time_ns, Observed::classify_begin, frame);
    }
    void sent(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept override {
        add(time_ns, Observed::frame_sent, frame);
    }

    std::vector<Frame> frames;
    std::vector<Bytes> contents;

  private:
    void add(std::uint64_t time_ns, Observed kind, std::span<const std::byte> frame) {
        frames.push_back({.time_ns = time_ns, .kind = kind, .bytes = frame.size()});
        Bytes copy(frame.size());
        std::ranges::copy(frame, std::as_writable_bytes(std::span{copy}).begin());
        contents.push_back(std::move(copy));
    }
};

class CapturedProcess : public Process {
  public:
    explicit CapturedProcess(Frames* capture) : Process{capture} {}
    void TestBody() override {}

    /// Two pings, the second one without a buffer for its answer, and a stop.
    void run_guest() {
        start();
        static_cast<void>(offer_buffer());
        transmit(1, ping(1));
        run(kMs);
        transmit(3, ping(2));
        run(kMs);
        static_cast<void>(stop(1));
        device_.finish();
    }
};

/// The frames in both directions, also one that the device drops.
TEST(ProcessCapture, FramesAtTheCable) {
    Frames capture;
    CapturedProcess process{&capture};
    process.run_guest();
    ASSERT_EQ(capture.contents.size(), 4);
    for (std::uint8_t sequence = 1; sequence <= 2; ++sequence) {
        const std::size_t first = std::size_t{2} * (sequence - 1U);
        EXPECT_EQ(capture.contents.at(first), ping(sequence));
        const Bytes& answer = capture.contents.at(first + 1);
        ASSERT_EQ(answer.size(), 98);
        EXPECT_EQ(answer.at(34), 0);  // ICMP echo reply.
        EXPECT_EQ(answer.at(41), sequence);
    }
    EXPECT_TRUE(std::ranges::contains(process.tee_->entries(), DROP_BASE + 7, &Entry::value));
}

TEST(ProcessCapture, ChangesNothingElse) {
    Entries entries;
    Lines lines;
    {
        CapturedProcess process{nullptr};
        process.run_guest();
        entries = process.tee_->entries();
        lines = process.take_lines();
    }
    Frames capture;
    CapturedProcess process{&capture};
    process.run_guest();
    EXPECT_EQ(process.tee_->entries(), entries);
    EXPECT_EQ(process.take_lines(), lines);
}

/// In the order in which they happen, also for a frame that arrives when another one leaves.
TEST(ProcessCapture, OrderOfTheFrames) {
    Frames capture;
    CapturedProcess process{&capture};
    process.start();
    // The queues send without a pause, 79 ns for each frame, while the firmware runs one pass.
    // The answers arrive at its end, which comes at every place in a frame.
    for (std::uint64_t place = 0; place < 79; ++place) {
        for (const std::uint32_t queue : {1U, 3U, 5U, 7U}) {
            for (int frame = 0; frame < 16; ++frame) {
                process.next_ = kGuest + kBuffers;
                process.transmit(queue, ping(1));
            }
            process.machine_->ring_doorbell(queue);
        }
        process.machine_->run_until(process.machine_->now_ns() + place);
        process.machine_->raise_event(EVENT_MBOX);
        process.run(kMs);
    }
    std::vector<Frames::Frame> expected;
    bool same_time = false;
    for (const Entry& entry : process.tee_->entries()) {
        if (entry.kind == Observed::frame_sent || entry.kind == Observed::classify_begin) {
            same_time |= !expected.empty() && expected.back().time_ns == entry.time_ns &&
                         expected.back().kind != entry.kind;
            expected.push_back({.time_ns = entry.time_ns, .kind = entry.kind, .bytes = 98});
        }
    }
    EXPECT_TRUE(same_time);
    EXPECT_EQ(capture.frames, expected);
}

}  // namespace
}  // namespace nic
