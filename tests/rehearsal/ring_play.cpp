#include "ring_play.hpp"

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/judged.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "machine.hpp"
#include "play.hpp"
#include "tests/directed/rings.hpp"
#include "tests/directed/traffic.hpp"

namespace rehearsal {

using directed::Bytes;

namespace {

std::uint16_t ring_size(nic::Profile profile) { return profile == nic::Profile::small ? 8 : 256; }

}  // namespace

void Tamper::observe(const nic::Observation& entry) noexcept {
    edit_(
        entry,
        [this](nic::Observation seen) {
            seen.number = number_++;
            behind_->observe(seen);
        },
        *memory_);
}

std::uint64_t AnyLatency::latency_ns(std::uint32_t queue, std::uint64_t /*chain*/,
                                     nic::DmaStep step) noexcept {
    if (const auto fixed = fixed_.find({queue, step}); fixed != fixed_.end()) {
        return fixed->second;
    }
    if (!any_) {
        return DEFAULT_NS;
    }
    // Many short ones, some that end at once, and some of the longest.
    switch (random_() % 8) {
        case 0:
            return 0;
        case 1:
            return longest_ns_;
        default:
            return random_() % 40 * 100;
    }
}

RingPlay::RingPlay(const Setup& setup)
    : memory_{ring_size(setup.profile)},
      latency_{setup.habits.seed, nic::checks::longest_dma_ns(setup.profile)},
      control_{2 * nic::checks::spec::numbers(setup.profile).pairs},
      invariants_{setup.invariants},
      follower_{setup.invariants},
      before_{setup.before} {
    nic::PowerOn options = setup.options;
    options.timing = &latency_;
    card_ = std::make_unique<nic::checks::JudgedMachine>(
        setup.profile, options,
        nic::checks::Judgement{.stage = 2,
                               .part = setup.habits.part,
                               .card_part = setup.habits.card_part,
                               .left_out = {}},
        [&](nic::Profile of, const nic::PowerOn& with, nic::Observer& observer,
            nic::Scheduler& scheduler) {
            nic::PowerOn connected = with;
            nic::Observer* target = &observer;
            if (setup.tamper) {
                tamper_ = std::make_unique<Tamper>(setup.tamper, observer, memory_);
                target = tamper_.get();
            }
            if (setup.cable) {
                cable_ = std::make_unique<BadCable>(setup.cable, *with.wire);
                connected.wire = cable_.get();
            }
            return make_machine(of, connected, *target, scheduler, setup.habits);
        },
        this, &follower_);
    run_for(1'000'000);
    card_->set_memory(memory_.regions());
    set_up_rings(setup.base);
    for (std::uint32_t queue = 0; queue <= control_; ++queue) {
        if ((setup.enabled & (1U << queue)) != 0) {
            card_->set_host_enable(queue, true);
        }
    }
    card_->set_driver_ok(kAllFeatures);
    run_for(100'000);
}

void RingPlay::set_up_rings(std::uint16_t base) {
    for (std::uint32_t queue = 0; queue <= control_; ++queue) {
        memory_.set_available(queue, base);
        memory_.set_used(queue, base);
        taken_[queue] = base;
        for (std::uint16_t head = 0;
             queue < control_ && queue % 2 == 0 && head < memory_.ring_size(); ++head) {
            memory_.offer_receive(queue, head);
        }
        card_->set_ring(queue, memory_.ring(queue, base));
    }
}

void RingPlay::restart_device() {
    constexpr int kSteps = 600;
    card_->request_reset();
    for (std::uint32_t queue = 0; queue <= control_; ++queue) {
        card_->set_host_enable(queue, false);
    }
    for (int step = 0; step < kSteps && card_->peek(REG_HOST_STATE) != 0; ++step) {
        run_for(100'000);
    }
    set_up_rings(0);
    for (std::uint32_t queue = 0; queue <= control_; ++queue) {
        card_->set_host_enable(queue, true);
    }
    card_->set_driver_ok(kAllFeatures);
}

void RingPlay::settle() {
    constexpr int kSteps = 400;
    const auto open = [&] {
        const auto& timeline = card_->suite().timeline();
        for (std::uint32_t queue = 0; queue <= control_; ++queue) {
            // A chain that waits for tokens is not in flight yet.
            const bool waits = (queue % 2 == 1 || queue == control_) &&
                               memory_.used(queue) != memory_.available(queue);
            if (timeline.device.queue_state(queue) == nic::checks::spec::kRun &&
                (waits || !timeline.rings.queues()[queue].chains.empty())) {
                return true;
            }
        }
        return false;
    };
    for (int step = 0; step < kSteps && open(); ++step) {
        run_for(100'000);
    }
}

void RingPlay::offer(std::uint32_t queue, const Bytes& frame) {
    const std::uint16_t head = next_head_[queue]++ % memory_.ring_size();
    memory_.offer_transmit(queue, head, frame);
}

void RingPlay::transmit(std::uint32_t queue, const Bytes& frame) {
    offer(queue, frame);
    card_->ring_doorbell(queue);
}

void RingPlay::after(const nic::Access& /*access*/, nic::Stimulus& stimulus) noexcept {
    if (invariants_ != nullptr && invariants_->wants_bank()) {
        invariants_->show_bank(stimulus);
    }
}

void RingPlay::offer_command(const Bytes& bytes) {
    memory_.offer_command(control_, 0, bytes);
    if (invariants_ != nullptr) {
        invariants_->offer_command(bytes, kAllFeatures);
    }
}

void RingPlay::command(const Bytes& bytes) {
    offer_command(bytes);
    card_->ring_doorbell(control_);
    settle();
}

void RingPlay::refill() {
    for (std::uint32_t queue = 0; queue < control_; queue += 2) {
        while (taken_[queue] != memory_.used(queue)) {
            const auto element = memory_.element(queue, taken_[queue]++);
            memory_.offer_receive(queue, static_cast<std::uint16_t>(element.head));
        }
    }
}

std::vector<nic::checks::Violation> RingPlay::finish() {
    run_for(1'000'000);
    return card_->finish();
}

}  // namespace rehearsal
