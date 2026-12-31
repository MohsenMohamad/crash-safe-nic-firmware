#include "host/checks/queue_coverage.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "host/checks/device_view.hpp"
#include "host/checks/host_view.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/ring_view.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/command.hpp"
#include "host/reference/ring.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

using reference::Direction;
using reference::Kind;

constexpr std::array kKinds = {
    Kind::promisc,  Kind::allmulti,     Kind::mac_table_set, Kind::mac_addr_set, Kind::vlan_add,
    Kind::vlan_del, Kind::vq_pairs_set, Kind::rss_config,    Kind::coal_tx_set,  Kind::coal_rx_set};
constexpr std::array<std::string_view, 6> kStates = {"DISABLED", "RUN",    "STOPPING",
                                                     "ABORTING", "HALTED", "ERROR"};
/// Behind the value 0, which is no command.
constexpr std::array<std::string_view, 7> kCommands = {"",       "START",   "STOP", "ABORT",
                                                       "RESUME", "RELEASE", "FORCE"};
constexpr std::array<std::string_view, 3> kDirections = {"RX", "TX", "control"};
constexpr std::array<std::string_view, 8> kCauses = {"",        "pending",  "index", "length",
                                                     "address", "indirect", "order", "size"};
constexpr std::array<std::string_view, 6> kPackets = {"TCP",   "UDP",    "other IP",
                                                      "no IP", "tagged", "fragment"};
/// The drops for which the settings matter, by their counter.
constexpr std::array<std::pair<std::uint32_t, std::string_view>, 7> kDrops = {{{4, "MODE"},
                                                                               {5, "VLAN"},
                                                                               {6, "QUEUE"},
                                                                               {7, "NO_BUFFER"},
                                                                               {8, "BUFFER_SIZE"},
                                                                               {9, "DISCARD"},
                                                                               {10, "RING_ERROR"}}};

std::string state_bin(std::uint32_t state, std::string_view event, Direction direction) {
    return std::format("X-04 {}, {}, {}", kStates.at(state), event,
                       kDirections.at(std::to_underlying(direction)));
}

std::string error_bin(std::uint32_t cause, Direction direction, bool others) {
    return std::format("X-08 {}, {}, {}", kCauses.at(cause),
                       kDirections.at(std::to_underlying(direction)),
                       others ? "others in flight" : "none in flight");
}

std::string drop_bin(std::string_view reason, bool rss, bool old) {
    return std::format("X-07 {}, RSS {}, {} generation", reason, rss ? "on" : "off",
                       old ? "old" : "new");
}

std::string steering_bin(std::optional<std::uint32_t> pairs, std::string_view packet) {
    return pairs ? std::format("X-14 {} pairs, {}", *pairs, packet)
                 : std::format("X-14 RSS, {}", packet);
}

constexpr std::string_view kAbortingInAReset = "ABORTING in a reset";

/// What makes a notification due, or would do so if the queue did not stop.
std::string coalescing_bin(std::string_view reason, std::string_view state) {
    return std::format("X-09 {}, {}", reason, state);
}

/// The table of X-06, without the pairs that cannot happen: START and RESUME need an enabled
/// queue and no reset, RELEASE needs a reset, and only STOPPING and ABORTING end by
/// themselves.
bool can_change(std::uint32_t command, std::string_view event) {
    const bool runs = command == spec::kStartQueue || command == spec::kResumeQueue;
    if (event == "enable") {
        return !runs;
    }
    if (event == "reset") {
        return command != spec::kReleaseQueue;
    }
    if (event == "HALTED") {
        return command == spec::kAbortQueue || command == spec::kForceQueue;
    }
    return true;
}

/// DISABLED and HALTED have nothing in flight, and the control queue finds an error only
/// when its one chain has ended.
bool has_dma(std::uint32_t state, Direction direction) {
    return state != spec::kDisabled && state != spec::kHalted &&
           (state != spec::kError || direction != Direction::control);
}

std::string_view packet_of(std::span<const std::uint8_t> frame) {
    constexpr std::size_t kType = 12;
    constexpr std::size_t kNetwork = 14;
    constexpr std::uint8_t kFragmentHeader = 44;
    const auto byte = [&](std::size_t place) -> std::uint32_t {
        return place < frame.size() ? frame[place] : 0;
    };
    const std::uint32_t type = (byte(kType) << 8U) | byte(kType + 1);
    std::uint32_t protocol = 0;
    if (type == 0x8100) {
        return "tagged";
    }
    if (type == 0x0800) {
        protocol = byte(kNetwork + 9);
        if ((((byte(kNetwork + 6) << 8U) | byte(kNetwork + 7)) & 0x3FFFU) != 0) {
            return "fragment";
        }
    } else if (type == 0x86DD) {
        protocol = byte(kNetwork + 6);
        if (protocol == kFragmentHeader) {
            return "fragment";
        }
    } else {
        return "no IP";
    }
    if (protocol == 6) {
        return "TCP";
    }
    return protocol == 17 ? "UDP" : "other IP";
}

}  // namespace

QueueCoverage::QueueCoverage(std::uint32_t pairs, std::uint32_t part) {
    add_names(pairs);
    if (part < 3) {
        return;
    }
    for (const std::string_view state : {std::string_view{"RUN"}, std::string_view{"STOPPING"},
                                         std::string_view{"ABORTING"}, kAbortingInAReset}) {
        bins_[coalescing_bin("timer", state)] = 0;
    }
    // No chain is used in ABORTING.
    for (const std::string_view state : {"RUN", "STOPPING"}) {
        bins_[coalescing_bin("count", state)] = 0;
        bins_[coalescing_bin("both at once", state)] = 0;
    }
}

/// X-04 and X-08.
void QueueCoverage::add_state_names() {
    for (const Direction direction :
         {Direction::receive, Direction::transmit, Direction::control}) {
        for (std::uint32_t state = 0; state < kStates.size(); ++state) {
            for (const std::string_view event : {"stop", "enable", "reset"}) {
                bins_[state_bin(state, event, direction)] = 0;
            }
            for (const std::string_view event : {"DMA completion", "DMA stuck"}) {
                if (has_dma(state, direction)) {
                    bins_[state_bin(state, event, direction)] = 0;
                }
            }
        }
        for (std::uint32_t cause = 1; cause < kCauses.size(); ++cause) {
            bins_[error_bin(cause, direction, false)] = 0;
            if (direction != Direction::control) {
                bins_[error_bin(cause, direction, true)] = 0;
            }
        }
    }
}

/// X-05 and X-06.
void QueueCoverage::add_command_names() {
    for (std::uint32_t command = 1; command < kCommands.size(); ++command) {
        for (const std::string_view state : kStates) {
            bins_[std::format("X-05 {}, {}", state, kCommands.at(command))] = 0;
        }
        for (const std::string_view event : {"disable", "enable", "reset", "HALTED"}) {
            if (can_change(command, event)) {
                bins_[std::format("X-06 {} before {}", event, kCommands.at(command))] = 0;
            }
        }
    }
    for (const std::string_view command : {"START", "RESUME"}) {
        for (const std::string_view guard : {"host enable", "DRIVER_OK"}) {
            bins_[std::format("X-05 {} without {}", command, guard)] = 0;
        }
    }
}

void QueueCoverage::add_names(std::uint32_t pairs) {
    add_state_names();
    add_command_names();
    for (const Kind kind : kKinds) {
        for (const std::string_view with :
             {"idle", "old generation held", "reset raised", "control queue stopping"}) {
            bins_[std::format("X-02 {}, {}", name(kind), with)] = 0;
        }
    }
    for (const auto& [number, reason] : kDrops) {
        for (const bool rss : {false, true}) {
            bins_[drop_bin(reason, rss, false)] = 0;
            bins_[drop_bin(reason, rss, true)] = 0;
        }
    }
    for (const std::string_view packet : kPackets) {
        bins_[steering_bin(std::nullopt, packet)] = 0;
        for (std::uint32_t used = 1; used <= pairs; ++used) {
            bins_[steering_bin(used, packet)] = 0;
        }
    }
}

void QueueCoverage::observe(const Observation& entry, const Timeline& before) {
    if (before.part == 0) {
        return;
    }
    follow_command(entry, before);
    if (before.part >= 3) {
        count_coalescing(entry, before);
        count_silent_timers(entry, before);
    }
    switch (entry.kind) {
        case Observed::level:
            count_levels(entry, before);
            break;
        case Observed::read:
            if (const auto read =
                    spec::queue_register(entry.address, before.device.numbers().queues());
                read && read->offset == REG_Q_STATE) {
                since_.at(read->queue) = {};
            }
            break;
        case Observed::write:
            count_queue_command(entry, before);
            break;
        case Observed::dma_end:
            if ((entry.value & NO_EFFECT) == 0) {
                count_state(entry.address, "DMA completion", before);
            }
            break;
        case Observed::pass_end:
            count_stuck(entry, before);
            break;
        case Observed::classify_begin:
        case Observed::classify_end:
        case Observed::frame_end:
            count_frame(entry, before);
            break;
        default:
            break;
    }
}

/// X-02. A command counts for everything that it has met, and as idle for nothing.
void QueueCoverage::follow_command(const Observation& entry, const Timeline& before) {
    const auto& pending = before.host.model().pending();
    if (!before.host.command() || !pending) {
        held_ = false;
        reset_ = false;
        stopping_ = false;
        return;
    }
    const DeviceView& device = before.device;
    held_ |= !device.table_is_idle();
    reset_ |= device.reset_requested();
    stopping_ |= device.queue_state(device.numbers().queues() - 1) == spec::kStopping;
    const Kind kind = pending->verdict.kind;
    if ((!device.completes_command(entry) && !device.empties_slot(entry)) ||
        !std::ranges::contains(kKinds, kind)) {
        return;
    }
    const auto count_with = [&](bool met, std::string_view with) {
        if (met) {
            count(std::format("X-02 {}, {}", name(kind), with));
        }
    };
    count_with(!held_ && !reset_ && !stopping_, "idle");
    count_with(held_, "old generation held");
    count_with(reset_, "reset raised");
    count_with(stopping_, "control queue stopping");
}

void QueueCoverage::count_state(std::uint32_t queue, std::string_view event,
                                const Timeline& before) {
    const Direction direction = reference::direction_of(queue, before.device.numbers().pairs);
    const std::uint32_t state = before.device.queue_state(queue);
    if (const auto bin = bins_.find(state_bin(state, event, direction)); bin != bins_.end()) {
        ++bin->second;
    }
}

/// X-04 for the calls of the host, X-08, and what X-06 needs.
void QueueCoverage::count_levels(const Observation& entry, const Timeline& before) {
    const std::uint32_t queues = before.device.numbers().queues();
    if (entry.address == spec::reg(REG_HOST_STATE) && (entry.value & spec::kResetRequest) != 0) {
        for (std::uint32_t queue = 0; queue < queues; ++queue) {
            count_state(queue, "reset", before);
            since_.at(queue).reset = true;
        }
        return;
    }
    const auto told = spec::queue_register(entry.address, queues);
    if (!told) {
        return;
    }
    Since& since = since_.at(told->queue);
    if (told->offset == REG_Q_HOST) {
        const bool on = (entry.value & 1U) != 0;
        if (on == before.device.host_enabled(told->queue)) {
            // An injected pending bit, which changes nothing.
            return;
        }
        (on ? since.enabled : since.disabled) = true;
        count_state(told->queue, on ? "enable" : "stop", before);
    } else if (told->offset == REG_Q_STATE && entry.value == spec::kHalted) {
        since.halted = true;
    } else if (told->offset == REG_Q_ERR && entry.value > 0 && entry.value < kCauses.size()) {
        count(error_bin(entry.value,
                        reference::direction_of(told->queue, before.device.numbers().pairs),
                        !before.rings.queues().at(told->queue).chains.empty()));
    }
}

/// X-05 and X-06.
void QueueCoverage::count_queue_command(const Observation& entry, const Timeline& before) {
    const DeviceView& device = before.device;
    const auto written = spec::queue_register(entry.address, device.numbers().queues());
    if (!written || written->offset != REG_Q_CMD || entry.value == 0 ||
        entry.value >= kCommands.size()) {
        return;
    }
    const std::string_view command = kCommands.at(entry.value);
    const std::uint32_t state = device.queue_state(written->queue);
    count(std::format("X-05 {}, {}", kStates.at(state), command));
    if ((entry.value == spec::kStartQueue && state == spec::kDisabled) ||
        (entry.value == spec::kResumeQueue && state == spec::kHalted)) {
        if (!device.host_enabled(written->queue)) {
            count(std::format("X-05 {} without host enable", command));
        }
        if (!device.driver_ok()) {
            count(std::format("X-05 {} without DRIVER_OK", command));
        }
    }
    const Since since = std::exchange(since_.at(written->queue), {});
    const auto count_before = [&](bool met, std::string_view event) {
        if (met && can_change(entry.value, event)) {
            count(std::format("X-06 {} before {}", event, command));
        }
    };
    count_before(since.disabled, "disable");
    count_before(since.enabled, "enable");
    count_before(since.reset, "reset");
    count_before(since.halted, "HALTED");
}

/// An operation counts once in each state in which it is older than any that ends.
void QueueCoverage::count_stuck(const Observation& entry, const Timeline& before) {
    for (const std::uint32_t queue : spec::SetBits{before.rings.busy()}) {
        const auto begin = before.rings.oldest_begin_ns(queue);
        if (!begin || entry.time_ns <= *begin + (spec::kDeadlineUs * spec::kNsPerUs)) {
            continue;
        }
        const Stuck found{.begin_ns = *begin, .state = before.device.queue_state(queue)};
        if (std::exchange(stuck_.at(queue), found) != found) {
            count_state(queue, "DMA stuck", before);
        }
    }
}

/// X-07 and X-14.
void QueueCoverage::count_frame(const Observation& entry, const Timeline& before) {
    if (entry.kind == Observed::classify_begin) {
        generations_[entry.address] = entry.value;
        return;
    }
    const bool classified = entry.kind == Observed::classify_end;
    if (classified && entry.value < DROP_BASE) {
        count_steering(entry.address, before);
        return;
    }
    for (const auto& [number, reason] : kDrops) {
        if (entry.value == DROP_BASE + number) {
            count_drop(entry.address, reason, before);
        }
    }
    generations_.erase(entry.address);
}

void QueueCoverage::count_drop(std::uint32_t frame, std::string_view reason,
                               const Timeline& before) {
    const auto generation = generations_.find(frame);
    if (generation == generations_.end()) {
        return;
    }
    if (const Bank* bank = before.host.bank(generation->second); bank != nullptr) {
        count(drop_bin(reason, bank->settings.rss.has_value(),
                       generation->second != before.device.generation()));
    }
}

void QueueCoverage::count_steering(std::uint32_t frame, const Timeline& before) {
    const auto found = before.host.frames().find(frame);
    if (found == before.host.frames().end()) {
        return;
    }
    const auto generation = found->second.generation;
    const Bank* bank = generation ? before.host.bank(*generation) : nullptr;
    if (bank != nullptr) {
        const auto pairs = bank->settings.rss ? std::nullopt : std::optional{bank->settings.pairs};
        if (const auto bin = bins_.find(steering_bin(pairs, packet_of(found->second.bytes)));
            bin != bins_.end()) {
            ++bin->second;
        }
    }
}

/// X-09, for a used chain and for the timer in RUN.
void QueueCoverage::count_coalescing(const Observation& entry, const Timeline& before) {
    if ((entry.kind != Observed::used_index && entry.kind != Observed::available_flags) ||
        entry.address >= before.rings.queues().size()) {
        return;
    }
    const std::uint32_t state = before.device.queue_state(entry.address);
    if (state != spec::kRun && state != spec::kStopping) {
        return;
    }
    const RingView::Queue& queue = before.rings.queues()[entry.address];
    const reference::Coalescing setting = before.rings.coalescing(entry.address, before.device);
    const bool timed = queue.unreported.due_ns(setting) == entry.time_ns;
    if (entry.kind == Observed::available_flags) {
        const bool other =
            queue.report.time_ns == entry.time_ns && queue.report.due > queue.report.flag_reads;
        if (timed && !other && state == spec::kRun) {
            count(coalescing_bin("timer", kStates.at(state)));
        }
    } else if (setting.packets != 0 && setting.usecs != 0 &&
               queue.unreported.number() + 1 >= setting.packets) {
        count(coalescing_bin(timed ? "both at once" : "count", kStates.at(state)));
        if (timed) {
            silent_ns_.at(entry.address) = entry.time_ns;
        }
    }
}

/// X-09, for a time that is over while the queue stops.
void QueueCoverage::count_silent_timers(const Observation& entry, const Timeline& before) {
    for (const std::uint32_t queue : spec::SetBits{before.rings.busy()}) {
        const RingView::Queue& at = before.rings.queues()[queue];
        const auto due = at.unreported.due_ns(before.rings.coalescing(queue, before.device));
        if (at.leaving == RingView::Leaving::none || !due || *due >= entry.time_ns ||
            *due <= at.left_ns || std::exchange(silent_ns_.at(queue), due) == due) {
            continue;
        }
        const std::uint32_t state = before.device.queue_state(queue);
        const bool in_a_reset = state == spec::kAborting && before.device.reset_requested();
        if (state == spec::kStopping || state == spec::kAborting) {
            count(coalescing_bin("timer", in_a_reset ? kAbortingInAReset : kStates.at(state)));
        }
    }
}

std::vector<std::string> QueueCoverage::empty_bins() const {
    std::vector<std::string> empty;
    for (const auto& [name, count] : bins_) {
        if (count == 0) {
            empty.push_back(name);
        }
    }
    return empty;
}

void QueueCoverage::add(const QueueCoverage& run) {
    for (const auto& [name, count] : run.bins_) {
        bins_[name] += count;
    }
}

}  // namespace nic::checks
