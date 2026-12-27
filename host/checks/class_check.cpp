#include "host/checks/class_check.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/classifier.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

constexpr std::uint64_t kControlVlan = std::uint64_t{1} << 19U;

}  // namespace

void ClassCheck::observe(const Observation& entry, const Timeline& before) {
    if (!ended_.empty()) {
        std::erase_if(ended_, [&](const Ended& ended) { return judge_frame(ended, before); });
    }
    if (before.part >= 1 && entry.kind != Observed::read) {
        check_delivery(entry, before);
    }
    if (entry.kind == Observed::classify_begin || entry.kind == Observed::classify_end) {
        follow_frame(entry, before);
    }
}

void ClassCheck::follow_frame(const Observation& entry, const Timeline& before) {
    if (entry.kind == Observed::classify_begin) {
        const auto link = before.device.value(spec::reg(REG_LINK_STATE), entry.time_ns);
        open_[entry.address] = {
            .generation = entry.value,
            .conditions = {.link_up = (link.value_or(0) & 1U) != 0,
                           .vlan_filter = (before.device.features() & kControlVlan) != 0}};
    } else {
        const auto open = open_.find(entry.address);
        const auto frame = before.host.frames().find(entry.address);
        if (open == open_.end() || frame == before.host.frames().end()) {
            return;
        }
        Ended ended{.end = entry, .frame = frame->second, .open = open->second};
        open_.erase(open);
        if (!judge_frame(ended, before)) {
            ended_.push_back(std::move(ended));
        }
    }
}

/// CTL-17. The generations wrap, so the sign of their difference counts.
void ClassCheck::check_delivery(const Observation& entry, const Timeline& before) {
    if (before.device.completes_command(entry)) {
        completing_ = before.device.generation();
        return;
    }
    const std::uint32_t control = before.device.numbers().queues() - 1;
    if (entry.kind == Observed::dma_end && entry.address == control &&
        entry.value == std::to_underlying(DmaStep::status)) {
        completed_ = completing_;
        return;
    }
    if (entry.kind != Observed::guest_write || !completed_ || entry.address >= control) {
        return;
    }
    const std::uint32_t completed = *completed_;
    for (const RingView::Chain& chain : before.rings.queues()[entry.address].chains) {
        const bool written = std::ranges::any_of(chain.pieces, [&](const RingView::Piece& piece) {
            return entry.guest >= piece.address && entry.guest - piece.address < piece.touched;
        });
        if (written && chain.frame && chain.frame->generation - completed >= 0x80000000U) {
            fail(entry, "CTL-17",
                 std::format("write to a buffer of queue {} for frame {}", entry.address,
                             chain.frame->number),
                 std::format("a frame that holds {} or a later generation", hex(completed)),
                 hex(chain.frame->generation));
        }
    }
}

/// Returns whether the bank is known.
bool ClassCheck::judge_frame(const Ended& ended, const Timeline& before) {
    const Bank* bank = before.host.bank(ended.open.generation);
    if (bank == nullptr) {
        return false;
    }
    if (bank->problem) {
        return true;
    }
    sampled();
    ++outcomes_[ended.end.value];
    const auto outcome = classify(ended.frame.bytes, ended.open.conditions, bank->settings);
    const std::uint32_t expected =
        outcome.drop ? DROP_BASE + std::to_underlying(*outcome.drop) : outcome.pair;
    if (ended.end.value != expected) {
        fail(ended.end, "RXC-01",
             std::format("outcome of frame {}, {}", ended.end.address, outcome.reason),
             hex(expected), hex(ended.end.value));
    }
    return true;
}

}  // namespace nic::checks
