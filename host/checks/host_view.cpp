#include "host/checks/host_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

#include "host/checks/bank.hpp"
#include "host/checks/device_view.hpp"
#include "interface/observation.hpp"

namespace nic::checks {
namespace {

constexpr std::size_t kKeptBanks = 4;

}  // namespace

void HostView::post(std::span<const std::uint8_t> bytes, std::uint64_t features,
                    std::uint64_t now_ns) {
    command_ = Command{.bytes = {bytes.begin(), bytes.end()}, .posted_ns = now_ns};
    model_.post(bytes, features);
}

void HostView::receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                       std::uint64_t classify_ns) {
    frames_[next_frame_++] = {.bytes = {bytes.begin(), bytes.end()},
                              .arrival_ns = arrival_ns,
                              .end_ns = arrival_ns + classify_ns,
                              .generation = {}};
}

void HostView::show_bank(std::uint32_t generation, BankWords words) {
    std::erase_if(banks_, [&](const Shown& shown) { return shown.generation == generation; });
    if (banks_.size() == kKeptBanks) {
        banks_.erase(banks_.begin());
    }
    words_ = std::move(words);
    banks_.push_back({.generation = generation, .bank = decode(words_, model_.limits())});
    ++shown_;
}

const Bank* HostView::bank(std::uint32_t generation) const {
    const auto found = std::ranges::find(banks_, generation, &Shown::generation);
    return found == banks_.end() ? nullptr : &found->bank;
}

void HostView::apply(const Observation& entry, const DeviceView& device, bool committed) {
    holds_ = holds_next_;
    switch (entry.kind) {
        case Observed::write:
            if (device.completes_command(entry)) {
                model_.complete();
                command_.reset();
            } else if (device.empties_slot(entry)) {
                model_.drop(committed);
                command_.reset();
            } else if (device.completes_reset(entry)) {
                model_.reset();
                command_.reset();
            }
            break;
        case Observed::classify_begin:
            if (const auto frame = frames_.find(entry.address); frame != frames_.end()) {
                frame->second.generation = entry.value;
            }
            break;
        case Observed::classify_end:
            frames_.erase(entry.address);
            break;
        default:
            break;
    }
}

}  // namespace nic::checks
