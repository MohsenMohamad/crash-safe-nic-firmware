#include "host/checks/invariants.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/command.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::checks {
namespace {

constexpr std::uint32_t kCommit = 2;

bool is_stopped(std::uint32_t state) { return state == spec::kHalted || state == spec::kDisabled; }

std::string_view name_of(Observed kind) {
    switch (kind) {
        case Observed::guest_write:
            return "write to guest memory";
        case Observed::used_element:
            return "used element";
        case Observed::used_index:
            return "used index";
        case Observed::notify:
            return "notification";
        default:
            return "entry";
    }
}

}  // namespace

std::string to_string(const Broken& broken) {
    return std::format("{} | entry {} at {} ns | {} | expected {} | actual {}", broken.invariant,
                       broken.entry, broken.time_ns, broken.field, broken.expected, broken.actual);
}

Invariants::Invariants(Profile profile)
    : numbers_{spec::numbers(profile)},
      limits_{
          .pairs = numbers_.pairs, .unicast = numbers_.unicast, .multicast = numbers_.multicast},
      queues_(numbers_.queues()),
      settings_{std::make_shared<std::vector<reference::Settings>>()} {
    active_ = old_ = number_of(reference::reset_settings(limits_, reference::kFactoryAddress));
}

void Invariants::fail(const Observation& at, std::string_view invariant, std::string field,
                      std::string expected, std::string actual) {
    if (!broken_) {
        broken_ = {.invariant = invariant,
                   .entry = at.number,
                   .time_ns = at.time_ns,
                   .field = std::move(field),
                   .expected = std::move(expected),
                   .actual = std::move(actual)};
    }
}

// What the explorer tells

void Invariants::offer_command(std::span<const std::uint8_t> bytes, std::uint64_t features) {
    commands_.push_back({.bytes = {bytes.begin(), bytes.end()}, .features = features});
}

void Invariants::show_bank(const Stimulus& card) { show_bank(read_bank(card, numbers_)); }

/// INV-2: the old or the new settings, and behind a reset request also the reset values.
void Invariants::show_bank(const BankWords& words) {
    const Bank bank = decode(words, limits_);
    wants_bank_ = false;
    if (bank.problem) {
        fail(last_, "INV-2", bank.problem->field, bank.problem->expected, bank.problem->actual);
        return;
    }
    active_ = number_of(bank.settings);
    std::vector<Number> legal = {old_, next()};
    if ((host_state_ & spec::kResetRequest) != 0) {
        legal.append_range(after_reset());
    }
    if (std::ranges::contains(legal, active_)) {
        return;
    }
    const auto difference = reference::first_difference(settings_->at(next()), bank.settings);
    fail(last_, "INV-2", difference ? difference->field : "settings",
         difference ? difference->expected : "the old or the new settings",
         difference ? difference->actual : "others");
}

// The record

void Invariants::pass_time(std::uint64_t now_ns) {
    if (now_ns <= now_ns_) {
        return;
    }
    for (std::uint32_t queue = 0; queue < queues_.size(); ++queue) {
        const Queue& at = queues_[queue];
        if (at.stopped && !at.chains.empty()) {
            fail(last_, "INV-2", std::format("chains of queue {} when it has stopped", queue),
                 "each returned once or discarded once",
                 std::format("chain {} is neither", at.chains.front()));
        }
    }
    now_ns_ = now_ns;
}

void Invariants::observe(const Observation& entry) {
    pass_time(entry.time_ns);
    if (wants_bank_ && entry.time_ns > last_.time_ns) {
        fail(entry, "HARNESS", "show_bank", "a call right behind COMMIT", "none");
        wants_bank_ = false;
    }
    if (entry.kind != Observed::refused) {
        before_command_.reset();
    }
    switch (entry.kind) {
        case Observed::write:
            write(entry);
            break;
        case Observed::refused:
            // The device has ignored the command.
            if (before_command_) {
                queues_[before_command_->first] = std::move(before_command_->second);
                before_command_.reset();
            }
            break;
        case Observed::level:
            level(entry);
            break;
        case Observed::fetch:
            if (entry.address < queues_.size()) {
                queues_[entry.address].chains.push_back(entry.guest);
            }
            break;
        case Observed::guest_write:
        case Observed::used_element:
        case Observed::notify:
            judge_silence(entry);
            break;
        case Observed::used_index:
            judge_silence(entry);
            if (entry.address + 1 == queues_.size()) {
                end_command(entry);
            }
            end_chain(entry);
            break;
        case Observed::discard:
            end_chain(entry);
            break;
        case Observed::config_notify:
            if (silent_since_ns_ && entry.time_ns > *silent_since_ns_) {
                fail(entry, "INV-1", "notification of the configuration space",
                     "none until DRIVER_OK", "one");
            }
            break;
        default:
            break;
    }
    last_ = entry;
}

void Invariants::stop(std::uint32_t queue, std::uint64_t now_ns) {
    if (!queues_[queue].stopped) {
        queues_[queue].stopped = true;
        queues_[queue].since_ns = now_ns;
    }
}

void Invariants::write(const Observation& entry) {
    if (entry.address == spec::reg(REG_TBL_CTL)) {
        wants_bank_ |= entry.value == kCommit;
        return;
    }
    if (entry.address == spec::reg(REG_RESET_DONE) && (host_state_ & spec::kResetRequest) != 0) {
        if (!std::ranges::contains(after_reset(), active_)) {
            fail(entry, "INV-2", "settings at RESET_DONE", "the reset values", "others");
        }
        host_state_ = 0;
        silent_since_ns_ = entry.time_ns;
        old_ = active_;
        commands_.clear();
        for (std::uint32_t queue = 0; queue < queues_.size(); ++queue) {
            stop(queue, entry.time_ns);
        }
        return;
    }
    const auto place = spec::queue_register(entry.address, numbers_.queues());
    if (!place || place->offset != REG_Q_CMD) {
        return;
    }
    before_command_.emplace(place->queue, queues_[place->queue]);
    switch (entry.value) {
        case spec::kStartQueue:
        case spec::kResumeQueue:
            queues_[place->queue].stopped = false;
            break;
        case spec::kReleaseQueue:
        case spec::kForceQueue:
            // The states that these reach get no entry of their own.
            stop(place->queue, entry.time_ns);
            break;
        default:
            break;
    }
}

void Invariants::level(const Observation& entry) {
    if (entry.address == spec::reg(REG_HOST_STATE)) {
        host_state_ = entry.value;
        if ((entry.value & spec::kDriverOk) != 0) {
            silent_since_ns_.reset();
        }
        return;
    }
    const auto place = spec::queue_register(entry.address, numbers_.queues());
    if (place && place->offset == REG_Q_STATE && is_stopped(entry.value)) {
        stop(place->queue, entry.time_ns);
    }
}

void Invariants::judge_silence(const Observation& entry) {
    if (entry.address >= queues_.size()) {
        return;
    }
    const Queue& at = queues_[entry.address];
    if (at.stopped && entry.time_ns > at.since_ns) {
        fail(entry, "INV-1", std::format("{} of queue {}", name_of(entry.kind), entry.address),
             std::format("none behind its stop at {} ns", at.since_ns), "one");
    }
}

void Invariants::end_chain(const Observation& entry) {
    if (entry.address >= queues_.size()) {
        return;
    }
    if (std::erase(queues_[entry.address].chains, entry.guest) == 0) {
        fail(entry, "INV-2", std::format("chain {} of queue {}", entry.guest, entry.address),
             "fetched, and neither returned nor discarded before", "not so");
    }
}

/// The driver sees the end of the oldest command. From now on only its settings are legal.
void Invariants::end_command(const Observation& entry) {
    if (commands_.empty()) {
        fail(entry, "HARNESS", "used index of the control queue", "a command that was offered",
             "none");
        return;
    }
    const Number wanted = next();
    if (active_ != wanted) {
        const auto difference =
            reference::first_difference(settings_->at(wanted), settings_->at(active_));
        fail(entry, "INV-2", difference ? difference->field : "settings",
             difference ? difference->expected : "those of the command",
             difference ? difference->actual : "others");
    }
    old_ = active_;
    commands_.erase(commands_.begin());
}

// Settings as numbers

Invariants::Number Invariants::number_of(const reference::Settings& settings) {
    const auto known = std::ranges::find(*settings_, settings);
    const auto number = static_cast<Number>(known - settings_->begin());
    if (known == settings_->end()) {
        settings_->push_back(settings);
    }
    return number;
}

Invariants::Number Invariants::next() {
    if (commands_.empty()) {
        return old_;
    }
    const Command& first = commands_.front();
    if (!reference::judge(first.bytes, first.features, limits_).ok()) {
        return old_;
    }
    return number_of(reference::apply(first.bytes, settings_->at(old_), limits_));
}

std::vector<Invariants::Number> Invariants::after_reset() {
    std::vector<Number> found;
    for (const Number number : {old_, next()}) {
        found.push_back(number_of(reference::reset_settings(limits_, settings_->at(number).mac)));
    }
    return found;
}

// For the graph

std::vector<std::uint32_t> Invariants::key() const {
    std::vector<std::uint32_t> key = {host_state_, silent_since_ns_ ? 1U : 0U, old_, active_,
                                      static_cast<std::uint32_t>(commands_.size())};
    for (const Queue& queue : queues_) {
        key.push_back((queue.stopped ? 1U : 0U) |
                      (static_cast<std::uint32_t>(queue.chains.size()) << 1U));
    }
    return key;
}

bool Invariants::is_as_wanted(const Stimulus& card, Profile profile) {
    const std::uint32_t host = card.peek(REG_HOST_STATE);
    if ((host & spec::kResetRequest) != 0) {
        return false;
    }
    const std::uint32_t queues = spec::numbers(profile).queues();
    for (std::uint32_t queue = 0; queue < queues; ++queue) {
        const std::uint32_t base = REG_QUEUE_BASE + (queue * REG_QUEUE_STRIDE);
        const std::uint32_t state = card.peek(base + REG_Q_STATE);
        const bool runs = (host & spec::kDriverOk) != 0 && (card.peek(base + REG_Q_HOST) & 1U) != 0;
        if (runs ? state != spec::kRun && state != spec::kError : !is_stopped(state)) {
            return false;
        }
    }
    return true;
}

bool Invariants::command_waits(const Stimulus& card) const {
    const std::uint32_t host = card.peek(REG_HOST_STATE);
    const std::uint32_t base = REG_QUEUE_BASE + ((numbers_.queues() - 1) * REG_QUEUE_STRIDE);
    return !commands_.empty() && host == spec::kDriverOk &&
           (card.peek(base + REG_Q_HOST) & 1U) != 0 &&
           card.peek(base + REG_Q_STATE) != spec::kError;
}

}  // namespace nic::checks
