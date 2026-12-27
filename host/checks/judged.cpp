#include "host/checks/judged.hpp"

#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>

#include "host/checks/check.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/record_check.hpp"
#include "host/checks/ring_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::checks {
namespace {

bool is_completion(const nic::Access& access) {
    return access.write && access.address == spec::reg(REG_CC_DONE);
}

/// COMMIT is the only value of TBL_CTL that changes the active bank.
bool is_commit(const nic::Access& access) {
    return access.write && access.address == spec::reg(REG_TBL_CTL) && access.value == 2;
}

std::string open_work(const Timeline& timeline) {
    std::string open;
    const auto add = [&](bool left, const std::string& what) {
        if (left) {
            open += (open.empty() ? "" : ", ") + what;
        }
    };
    add(!timeline.host.frames().empty(), "a frame in classification");
    add(timeline.host.command().has_value(), "a command in the slot");
    std::size_t chains = 0;
    for (const RingView::Queue& queue : timeline.rings.queues()) {
        chains += queue.chains.size();
    }
    add(chains != 0, std::format("{} chains", chains));
    add(!timeline.device.table_is_idle(), "an old generation");
    add(timeline.device.events() != 0, "events " + event_names(timeline.device.events()));
    return open;
}

}  // namespace

template <typename Card>
bool Judged<Card>::completes(const nic::Access& access) {
    return is_completion(access);
}

template <typename Card>
bool Judged<Card>::commits(const nic::Access& access) {
    return is_commit(access);
}

template <typename Card>
std::uint32_t Judged<Card>::enabled_queues() const {
    const DeviceView& device = timeline().device;
    std::uint32_t queues = 0;
    for (std::uint32_t queue = 0; queue < device.numbers().queues(); ++queue) {
        queues |= device.host_enabled(queue) ? 1U << queue : 0U;
    }
    return queues;
}

template <typename Card>
bool Judged<Card>::require_rings(std::uint32_t queues, std::string_view call, bool starts) {
    std::string missing;
    for (std::uint32_t queue = 0; queue < timeline().rings.queues().size(); ++queue) {
        if ((queues & (1U << queue)) != 0 && !timeline().rings.queues()[queue].setup) {
            missing += std::format("{}queue {}", missing.empty() ? "" : ", ", queue);
        }
    }
    return part_ == 0 || !starts || missing.empty() ||
           suite_.require(false, call, "rings of each enabled queue", missing + " has none");
}

template <typename Card>
std::string Judged<Card>::unfinished_work(const Timeline& timeline) {
    return open_work(timeline);
}

std::uint64_t Taps::latency_ns(std::uint32_t queue, std::uint64_t chain, DmaStep step) noexcept {
    const std::uint64_t latency =
        timing_ != nullptr ? timing_->latency_ns(queue, chain, step) : DEFAULT_NS;
    suite_->latency(chain, step, latency);
    return latency;
}

void Taps::sent(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept {
    suite_->sent(time_ns, frame);
    if (wire_ != nullptr) {
        wire_->sent(time_ns, frame);
    }
}

template class Judged<Machine>;
template class Judged<Device>;

JudgedMachine::JudgedMachine(Profile profile, const PowerOn& options, const Judgement& judgement,
                             const Make& make, Scheduler* scheduler, Observer* observer)
    : Judged{profile, options, Cpu::firmware, judgement},
      scheduler_{scheduler},
      observer_{observer} {
    own(make(profile, connected(options), *this, *this));
}

void JudgedMachine::run_pass() {
    // An open wait ends within a step. The pass behind it may go further.
    constexpr std::uint64_t kLongestPassNs = spec::kAccessesPerPass * spec::kAccessNs;
    const std::uint64_t from_ns = now_ns();
    card().run_pass();
    if (const std::uint64_t to_ns = now_ns();
        has_guest_clock() && to_ns > from_ns + kLongestPassNs) {
        suite().step(from_ns, to_ns - kLongestPassNs);
    }
    show();
}

void JudgedMachine::observe(const Observation& entry) noexcept {
    suite().observe(entry);
    if (observer_ != nullptr) {
        observer_->observe(entry);
    }
}

void JudgedMachine::before(const nic::Access& access, Stimulus& stimulus) noexcept {
    before_access(access, stimulus);
    if (scheduler_ != nullptr) {
        scheduler_->before(access, *this);
    }
}

void JudgedMachine::after(const nic::Access& access, Stimulus& stimulus) noexcept {
    after_access(access, stimulus);
    if (scheduler_ != nullptr) {
        scheduler_->after(access, *this);
    }
}

JudgedDevice::JudgedDevice(Profile profile, const PowerOn& options, const Judgement& judgement,
                           const Make& make, Observer* observer)
    : Judged{profile, options, Cpu::test, judgement}, observer_{observer} {
    own(make(profile, connected(options), *this));
}

std::uint32_t JudgedDevice::read(std::uint32_t address) {
    const std::uint32_t value = card().read(address);
    after_access({.address = address, .value = value, .write = false}, card());
    return value;
}

void JudgedDevice::write(std::uint32_t address, std::uint32_t value) {
    const nic::Access access{.address = address, .value = value, .write = true};
    before_access(access, card());
    card().write(address, value);
    after_access(access, card());
}

void JudgedDevice::observe(const Observation& entry) noexcept {
    suite().observe(entry);
    if (observer_ != nullptr) {
        observer_->observe(entry);
    }
}

}  // namespace nic::checks
