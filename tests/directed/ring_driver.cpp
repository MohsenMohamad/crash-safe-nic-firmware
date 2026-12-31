#include "ring_driver.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <vector>

#include "bench.hpp"
#include "driver.hpp"
#include "host/checks/check.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "rings.hpp"
#include "stimuli.hpp"
#include "traffic.hpp"

namespace directed {

namespace spec = nic::checks::spec;
using nic::Observation;
using nic::Observed;

namespace {

std::uint16_t ring_size(nic::Profile profile) { return profile == nic::Profile::small ? 8 : 256; }

/// Memory and rings, 256 chains in each RX ring, the enables and DRIVER_OK, all at one time.
void connect(nic::Stimulus& card, GuestMemory& memory, const RingDriver::Setup& setup,
             std::uint32_t queues) {
    for (std::uint32_t queue = 0; queue < queues; ++queue) {
        const auto base = setup.bases.find(queue);
        const std::uint16_t first = base == setup.bases.end() ? std::uint16_t{0} : base->second;
        memory.set_available(queue, first);
        memory.set_used(queue, first);
        if (setup.receives && queue % 2 == 0 && queue + 1 != queues) {
            for (std::uint16_t head = 0; head < memory.ring_size(); ++head) {
                memory.offer_receive(queue, head);
            }
        }
    }
    setup.prepare(memory);
    card.set_memory(memory.regions());
    for (std::uint32_t queue = 0; queue < queues; ++queue) {
        const auto base = setup.bases.find(queue);
        card.set_ring(
            queue, memory.ring(queue, base == setup.bases.end() ? std::uint16_t{0} : base->second));
    }
    for (std::uint32_t queue = 0; queue < queues; ++queue) {
        if ((setup.without_enable & (1U << queue)) == 0) {
            card.set_host_enable(queue, true);
        }
    }
    if (setup.driver_ok) {
        card.set_driver_ok(kAllFeatures);
    }
}

nic::PowerOn with_taps(nic::PowerOn options, Latencies& latencies, Cable& cable) {
    options.timing = &latencies;
    options.wire = &cable;
    return options;
}

}  // namespace

std::uint64_t Latencies::latency_ns(std::uint32_t queue, std::uint64_t chain,
                                    nic::DmaStep step) noexcept {
    auto& known = places_[queue];
    auto place = std::ranges::find(known, chain);
    if (place == known.end()) {
        known.push_back(chain);
        place = std::prev(known.end());
    }
    const auto index = static_cast<std::uint64_t>(place - known.begin());
    if (const auto of_chain = chains_.find({queue, index, step}); of_chain != chains_.end()) {
        return of_chain->second;
    }
    const auto of_step = steps_.find({queue, step});
    return of_step != steps_.end() ? of_step->second : normal_ns;
}

void Cable::sent(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept {
    Frame& received = frames_.emplace_back(Frame{.time_ns = time_ns, .bytes = {}});
    for (const std::byte byte : frame) {
        received.bytes.push_back(std::to_integer<std::uint8_t>(byte));
    }
}

std::vector<Observation> RingRecord::of(Observed kind, std::uint32_t queue) const {
    std::vector<Observation> found;
    std::ranges::copy_if(entries_, std::back_inserter(found), [&](const Observation& entry) {
        return entry.kind == kind && entry.address == queue;
    });
    return found;
}

std::vector<std::uint64_t> RingRecord::times(Observed kind, std::uint32_t queue) const {
    std::vector<std::uint64_t> times;
    for (const Observation& entry : of(kind, queue)) {
        times.push_back(entry.time_ns - from_ns_);
    }
    return times;
}

std::vector<std::uint32_t> RingRecord::values(Observed kind, std::uint32_t queue) const {
    std::vector<std::uint32_t> values;
    for (const Observation& entry : of(kind, queue)) {
        values.push_back(entry.value);
    }
    return values;
}

std::optional<std::uint32_t> RingRecord::outcome(std::uint64_t frame) const {
    const auto ends = of(Observed::frame_end, static_cast<std::uint32_t>(frame));
    return ends.empty() ? std::nullopt : std::optional{ends.front().value};
}

std::span<const Observation> RingRecord::at(std::uint64_t time_ns) const {
    const auto found =
        std::ranges::equal_range(entries_, from_ns_ + time_ns, {}, &Observation::time_ns);
    return {found.begin(), found.end()};
}

std::size_t RingRecord::count(Observed kind) const {
    return static_cast<std::size_t>(std::ranges::count(entries_, kind, &Observation::kind));
}

nic::PowerOn RingDriver::connected(nic::PowerOn options) {
    return with_taps(options, latencies_, cable_);
}

RingDriver::RingDriver(const Setup& setup)
    : memory_{setup.regions.empty() ? GuestMemory{ring_size(setup.profile)}
                                    : GuestMemory{ring_size(setup.profile), setup.regions}},
      control_{(2 * spec::numbers(setup.profile).pairs)},
      bench_{connected(setup.options), setup.profile} {
    for (const auto& [queue, latency_ns] : setup.slow_data) {
        latencies_.set(queue, nic::DmaStep::data, latency_ns);
    }
    bench_.clear_start();
    card().run_until(kMillisecond);
    bench_.keep_entries();
    connect(card(), memory_, setup, control_ + 1);
    bench_.drain();
    mark();
}

std::optional<std::uint64_t> RingDriver::start_ns(std::uint32_t queue) const {
    const std::uint32_t command = spec::queue_reg(queue, REG_Q_CMD);
    const auto& entries = bench_.entries();
    const auto start = std::ranges::find_if(entries, [&](const Observation& entry) {
        return entry.kind == Observed::write && entry.address == command &&
               entry.value == spec::kStartQueue;
    });
    return start == entries.end() ? std::nullopt : std::optional{start->time_ns};
}

RingRecord RingDriver::record_from_start(std::uint32_t queue) const {
    return RingRecord{bench_.entries(), start_ns(queue).value_or(0)};
}

void RingDriver::connect_again(const Setup& setup) {
    for (std::uint32_t queue = 0; queue <= control_; ++queue) {
        card().set_host_enable(queue, false);
    }
    heads_.clear();
    connect(card(), memory_, setup, control_ + 1);
}

std::uint64_t RingDriver::chain(std::uint32_t queue, std::size_t place) const {
    const auto fetched = RingRecord{bench_.entries()}.of(Observed::fetch, queue);
    if (place >= fetched.size()) {
        ADD_FAILURE() << "queue " << queue << " has fetched " << fetched.size() << " chains";
        return ~std::uint64_t{0};
    }
    return fetched[place].guest;
}

void RingDriver::mark() { marked_ns_ = card().now_ns(); }

void RingDriver::offer(std::uint32_t queue, const Bytes& frame) {
    const std::uint16_t head = heads_[queue]++ % memory_.ring_size();
    memory_.offer_transmit(queue, head, frame);
}

void RingDriver::post(const Bytes& command) {
    memory_.offer_command(control_, 0, command);
    doorbell(control_);
}

std::uint32_t RingDriver::status() const {
    // The status byte stands right behind the command.
    const std::uint64_t descriptor = descriptor_table(control_) + 16;
    std::uint64_t address = 0;
    for (std::uint32_t i = 0; i < 4; ++i) {
        address |= std::uint64_t{memory_.read16(descriptor + (2 * std::uint64_t{i}))} << (16 * i);
    }
    return memory_.read(address, 1).front();
}

std::uint32_t RingDriver::command(const Bytes& command) {
    const std::uint16_t before = memory_.used(control_);
    const std::uint64_t end_ns = card().now_ns() + (40 * kMillisecond);
    post(command);
    while (memory_.used(control_) == before) {
        if (card().now_ns() > end_ns) {
            ADD_FAILURE() << "no used index within 40 ms";
            return 0xFFFFFFFF;
        }
        run_for(kMicrosecond);
    }
    bench_.drain();
    return status();
}

void RingDriver::finish(Chains chains) {
    using nic::checks::CheckId;
    constexpr int kSteps = 100;
    for (int step = 0; step < kSteps && !card().unfinished().empty(); ++step) {
        // Chains that wait for a notification need not wait for its time.
        for (std::uint32_t queue = 0; built_card_part() >= 3 && queue <= control_; ++queue) {
            card().expire_coalescing(queue);
        }
        run_for(kMillisecond / 10);
    }
    EXPECT_EQ(card().unfinished(), "") << "at the end of the row";
    card().expect_shutdown();
    if (chains == Chains::none) {
        bench_.finish({CheckId::harness, CheckId::registers, CheckId::loop, CheckId::time,
                       CheckId::trace, CheckId::host, CheckId::queue});
        return;
    }
    bench_.finish({CheckId::harness, CheckId::registers, CheckId::loop, CheckId::time,
                   CheckId::trace, CheckId::host, CheckId::queue, CheckId::rate, CheckId::ring,
                   CheckId::chain, CheckId::count});
}

RingDevice::RingDevice(nic::Profile profile, const nic::PowerOn& options)
    : memory_{ring_size(profile)}, bench_{with_taps(options, latencies_, cable_), profile} {
    bench_.keep_entries();
    connect(card(), memory_, {}, (2 * spec::numbers(profile).pairs) + 1);
    mark();
}

void RingDevice::start(std::uint32_t queue, std::uint32_t rate, std::uint32_t burst) {
    write(queue, REG_Q_RATE, rate);
    write(queue, REG_Q_BURST, burst);
    mark();
    write(queue, REG_Q_CMD, spec::kStartQueue);
}

void RingDevice::mark() { marked_ns_ = card().now_ns(); }

}  // namespace directed
