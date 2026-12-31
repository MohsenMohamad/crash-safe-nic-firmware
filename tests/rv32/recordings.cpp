#include "tests/rv32/recordings.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/journal.hpp"
#include "host/checks/judged.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "host/random/commands.hpp"
#include "host/random/generator.hpp"
#include "host/random/operation.hpp"
#include "host/random/player.hpp"
#include "host/random/random.hpp"
#include "host/reference/command.hpp"
#include "host/reference/settings.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"
#include "tests/directed/rings.hpp"
#include "tests/directed/traffic.hpp"

namespace rv32 {
namespace {

namespace spec = nic::checks::spec;
using nic::PowerOn;
using nic::Profile;
using nic::random::ByteString;
using nic::reference::Kind;
using Make = nic::checks::JudgedMachine::Make;

constexpr std::uint64_t kUs = 1'000;
constexpr std::uint64_t kMs = 1'000'000;
/// Longer than a sweep period, so that a sweep sees whatever is left.
constexpr std::uint64_t kSweepNs = 11 * kMs;

constexpr std::uint64_t kAllFeatures =
    (std::uint64_t{spec::kFeaturesHigh} << 32U) | spec::kFeaturesLow;
/// CTRL_VQ, MQ and VERSION_1, without which no driver starts (HIF-03).
constexpr std::uint64_t kFewestFeatures =
    (std::uint64_t{1} << 17U) | (std::uint64_t{1} << 22U) | (std::uint64_t{1} << 32U);

constexpr std::uint32_t kStage = 2;

/// The card of a recording, and the parts of stage 3 as in `Judgement`.
struct Setup {
    Make make;
    std::uint32_t part = 0;
    std::uint32_t card_part = 0;
};

constexpr std::array<std::uint8_t, 4> kVlanAdd = {2, 0, 100, 0};
/// A frame that holds an old generation for a while.
constexpr std::array<std::uint8_t, 60> kFrame = {0x02, 0x4E, 0x49, 0x43, 0x00, 0x01};
constexpr std::uint64_t kLongClassification = 200 * kUs;

/// A card with its host. Every check reads its record.
class Card final : private nic::Scheduler {
  public:
    /// The queues get empty rings if the card has them.
    Card(const Setup& setup, Profile profile, const PowerOn& options = {})
        : profile_{profile},
          memory_{profile == Profile::small ? std::uint16_t{8} : std::uint16_t{256}},
          machine_{
              profile,
              options,
              {.stage = kStage, .part = setup.part, .card_part = setup.card_part, .left_out = {}},
              setup.make,
              this} {
        if (setup.part == 0) {
            return;
        }
        machine_.set_memory(memory_.regions());
        for (std::uint32_t queue = 0; queue < queues(); ++queue) {
            machine_.set_ring(queue, memory_.ring(queue, 0));
        }
    }

    [[nodiscard]] nic::checks::JudgedMachine& host() { return machine_; }
    [[nodiscard]] directed::GuestMemory& memory() { return memory_; }
    [[nodiscard]] const nic::checks::Timeline& timeline() const {
        return machine_.suite().timeline();
    }
    [[nodiscard]] std::uint32_t queues() const { return spec::numbers(profile_).queues(); }

    void run_for(std::uint64_t time_ns) { machine_.run_until(machine_.now_ns() + time_ns); }

    void raise(std::uint32_t event) {
        event == EVENT_QUEUE ? machine_.raise_queue(0) : machine_.raise_event(event);
    }

    /// Makes the choice of the next event as long as it can be: the next run rotates, and
    /// the last rotating run has served `event`, so `event` comes last in its search.
    void choose_last(std::uint32_t event) {
        const auto& cpu = machine_.suite().timeline().cpu;
        const auto until_rotating = [&] {
            while ((cpu.runs() + 1) % spec::kRotatingEvery != 0) {
                raise(EVENT_MBOX);
                run_for(20 * kUs);
            }
        };
        until_rotating();
        // More than once if the sweep timer comes between.
        while (cpu.rotated() != event) {
            raise(event);
            run_for(20 * kUs);
            until_rotating();
        }
    }

    [[nodiscard]] bool command_waits() const {
        return machine_.suite().timeline().host.command().has_value();
    }
    /// Sends the command and runs until its status is there.
    void command(std::span<const std::uint8_t> bytes) {
        machine_.post_command(bytes);
        finish_command();
    }
    void finish_command() {
        const std::uint64_t limit_ns = machine_.now_ns() + (100 * kMs);
        while (command_waits()) {
            if (machine_.now_ns() > limit_ns) {
                throw std::runtime_error{"a command of a recording gets no status"};
            }
            machine_.run_pass();
        }
        run_for(100 * kUs);
    }

    /// Whether one pass, that has served this event, has written each of these commands to
    /// every queue. It must have swept too if the event is TIMER.
    [[nodiscard]] bool commanded_all_at_once(std::uint32_t event,
                                             std::span<const std::uint32_t> commands) const {
        const auto starts = machine_.suite().journal().starts();
        const auto& passes = starts.back().passes;
        return std::ranges::any_of(passes, [&](const nic::checks::PassRecord& pass) {
            return pass.event == event && (event != EVENT_TIMER || pass.swept) &&
                   std::ranges::all_of(commands, [&](std::uint32_t command) {
                       return std::cmp_equal(count(pass, command), queues());
                   });
        });
    }

    /// The CPU restarts right after the access with this number, counted from here.
    void restart_after(std::uint64_t accesses, std::uint32_t cause) {
        accesses_left_ = accesses;
        cause_ = cause;
    }
    [[nodiscard]] bool restart_is_due() const { return accesses_left_ != 0; }
    void cancel_restart() { accesses_left_ = 0; }

    /// Sets the event again in the instant after each clear, until the next call.
    void keep_pending(std::uint32_t events) { kept_ = events; }

    /// Ends the record. What a check found first, or nothing.
    [[nodiscard]] std::string finish() {
        const std::vector<nic::checks::Violation> violations = machine_.finish();
        return violations.empty() ? "" : to_string(violations.front());
    }

  private:
    /// How many queues got this command in the pass.
    [[nodiscard]] std::ptrdiff_t count(const nic::checks::PassRecord& pass,
                                       std::uint32_t command) const {
        return std::ranges::count_if(pass.accesses, [&](const auto& access) {
            const auto place = spec::queue_register(access.address, queues());
            return access.write && access.value == command && place && place->offset == REG_Q_CMD;
        });
    }
    void before(const nic::Access& /*access*/, nic::Stimulus& /*stimulus*/) noexcept override {}
    void after(const nic::Access& access, nic::Stimulus& stimulus) noexcept override {
        if (access.write && access.address == spec::reg(REG_EV_PENDING)) {
            for (std::uint32_t event = 0; event < EVENT_COUNT; ++event) {
                if ((access.value & kept_ & spec::bit(event)) != 0) {
                    stimulus.raise_event(event);
                }
            }
        }
        if (accesses_left_ == 0) {
            return;
        }
        --accesses_left_;
        if (accesses_left_ == 0) {
            stimulus.restart_cpu(cause_);
        }
    }

    Profile profile_;
    std::uint64_t accesses_left_ = 0;
    std::uint32_t cause_ = 2;
    std::uint32_t kept_ = 0;
    directed::GuestMemory memory_;
    nic::checks::JudgedMachine machine_;
};

/// Levels that change with their event and with the event lost, so that the handlers and
/// the sweep find them. Then every event is pending for a while.
std::string events(const Setup& setup, Profile profile) {
    // TIME_US wraps in the first sweep period.
    Card card{setup, profile, {.time_us = 0U - 5'000U, .hw_id = {}, .interface_version = {}}};
    nic::checks::JudgedMachine& host = card.host();
    // A queue is on in turn, while the driver is not ready. So none of them starts.
    const auto change = [&](std::uint32_t event, const auto& level) {
        level(true);
        card.run_for(100 * kUs);
        host.lose_next(event);
        level(false);
        card.run_for(kSweepNs);
    };
    card.run_for(kMs);
    for (std::uint32_t queue = 1; queue < card.queues(); ++queue) {
        change(EVENT_QUEUE, [&](bool first) { host.set_host_enable(queue, first); });
    }
    host.set_host_enable(0, true);
    card.run_for(kMs);
    // One sweep finds all of them lost. A lost TIMER is what `watchdog` is about.
    for (std::uint32_t event = 0; event < EVENT_COUNT; ++event) {
        if (event != EVENT_TIMER) {
            host.lose_next(event);
        }
    }
    host.set_driver_ok(kAllFeatures);
    host.set_link(false, 0);
    host.set_misuse(1);
    host.set_host_enable(0, false);
    host.hold_old_generation(true);
    host.post_command(kVlanAdd);
    // A header of zeros has the right length and a wrong checksum.
    constexpr std::array<std::uint8_t, 20> kRequest = {};
    host.post_request(kRequest);
    card.run_for(2 * kSweepNs);
    host.hold_old_generation(false);
    card.finish_command();
    // And one after the other.
    change(EVENT_LINK, [&](bool first) { host.set_link(first, 5'000'000); });
    change(EVENT_FATAL, [&](bool) { host.set_misuse(1); });
    change(EVENT_TABLE, [&](bool first) { host.hold_old_generation(first); });
    card.choose_last(EVENT_HOST);
    host.request_reset();
    card.run_for(kSweepNs);
    // Every handler, in the order of the priority and in that of the rotating passes.
    for (std::uint32_t event = 0; event < EVENT_COUNT; ++event) {
        card.raise(event);
    }
    card.run_for(100 * kUs);
    card.keep_pending(spec::kClearableEvents);
    for (std::uint32_t event = 0; event < EVENT_COUNT; ++event) {
        card.raise(event);
    }
    card.run_for(5 * kMs);
    card.keep_pending(0);
    card.run_for(kSweepNs);
    return card.finish();
}

/// Start step 1 refuses this hardware. The firmware only feeds the watchdog then.
std::string refused(const Setup& setup, const PowerOn& options) {
    Card card{setup, Profile::primary, options};
    card.run_for(10 * kUs);
    card.host().set_link(false, 0);
    card.run_for(10 * kUs);
    return card.finish();
}

nic::reference::Limits limits_of(Profile profile) {
    const spec::Numbers numbers = spec::numbers(profile);
    return {.pairs = numbers.pairs, .unicast = numbers.unicast, .multicast = numbers.multicast};
}

/// Every address differs in each of its bytes.
ByteString mac_table(std::uint32_t unicast, std::uint32_t multicast) {
    ByteString bytes = {1, 0};
    for (const std::uint32_t count : {unicast, multicast}) {
        bytes.insert(bytes.end(), {static_cast<std::uint8_t>(count), 0, 0, 0});
        for (std::uint32_t i = 0; i < 6 * count; ++i) {
            bytes.push_back(static_cast<std::uint8_t>(i));
        }
    }
    return bytes;
}

ByteString full_mac_table(const nic::reference::Limits& limits) {
    return mac_table(limits.unicast, limits.multicast);
}

/// Everything that makes the copy and the edit long: 128 table entries and the key.
ByteString largest_rss_config(std::uint32_t pairs) {
    ByteString bytes = {4, 1, 0x3F, 0, 0, 0, 127, 0, 0, 0};
    for (std::uint32_t entry = 0; entry < 128; ++entry) {
        bytes.push_back(static_cast<std::uint8_t>(entry % pairs));
        bytes.push_back(0);
    }
    bytes.push_back(static_cast<std::uint8_t>(pairs));
    bytes.push_back(0);
    bytes.push_back(static_cast<std::uint8_t>(nic::reference::kExampleKey.size()));
    bytes.insert(bytes.end(), nic::reference::kExampleKey.begin(),
                 nic::reference::kExampleKey.end());
    return bytes;
}

/// Every command, legal and with each of its faults, right at every limit.
std::string commands(const Setup& setup, Profile profile, std::uint64_t features) {
    const nic::reference::Limits limits = limits_of(profile);
    nic::reference::Settings settings = reset_settings(limits, nic::reference::kFactoryAddress);
    settings.vlans = {100};
    Card card{setup, profile};
    card.run_for(kMs);
    card.host().set_driver_ok(features);
    card.run_for(kMs);
    nic::random::Random random{1};
    for (nic::random::CommandChoice choice : nic::random::command_choices(features)) {
        for (std::uint32_t limit = 0; limit < limit_count(choice); ++limit) {
            choice.limit = limit;
            card.command(command_bytes(random, choice, settings, limits));
        }
    }
    if (features == kAllFeatures) {
        const nic::random::CommandChoice table{.kind = Kind::mac_table_set, .fault = {}};
        // Empty, full, one too many in each list, and as many as the window holds.
        const std::array<nic::random::ListSizes, 5> sizes = {
            {{.unicast = 0, .multicast = 0},
             {.unicast = limits.unicast, .multicast = limits.multicast},
             {.unicast = limits.unicast + 1, .multicast = limits.multicast},
             {.unicast = limits.unicast, .multicast = limits.multicast + 1},
             {.unicast = 340, .multicast = 341}}};
        for (const auto& size : sizes) {
            card.command(command_bytes(random, table, settings, limits, size));
        }
        card.command(full_mac_table(limits));
        card.command(largest_rss_config(limits.pairs));
        // Longer than the window, which is legal for MAC_TABLE_SET only.
        ByteString truncated(5'000, 0);
        truncated[0] = 1;
        card.command(truncated);
        truncated[0] = 2;
        card.command(truncated);
    }
    card.run_for(kSweepNs);
    return card.finish();
}

/// The inputs of docs/handoff/follow-up-checks.md, Longest passes, that no other recording
/// has. Each is served with the longest choice of the event.
std::string longest(const Setup& setup) {
    Card card{setup, Profile::primary};
    nic::checks::JudgedMachine& host = card.host();
    card.run_for(kMs);
    host.set_driver_ok(kAllFeatures);
    card.run_for(kMs);
    const nic::reference::Limits limits = limits_of(Profile::primary);
    for (const ByteString& command : {largest_rss_config(limits.pairs), full_mac_table(limits),
                                      mac_table(limits.unicast + 2, limits.multicast)}) {
        card.choose_last(EVENT_CTRL);
        card.command(command);
        // It waits after its COMMIT.
        card.choose_last(EVENT_CTRL);
        host.receive(kFrame, host.now_ns(), kLongClassification);
        card.command(command);
        // It waits before its BEGIN, and a TABLE pass does the rest.
        host.hold_old_generation(true);
        host.post_command(command);
        card.run_for(20 * kUs);
        card.choose_last(EVENT_TABLE);
        host.hold_old_generation(false);
        card.finish_command();
    }
    card.choose_last(EVENT_QUEUE);
    for (std::uint32_t queue = 0; queue < card.queues(); ++queue) {
        host.set_host_enable(queue, true);
    }
    card.run_for(kSweepNs);
    if (setup.part >= 1 &&
        !card.commanded_all_at_once(EVENT_QUEUE, std::array{spec::kStartQueue})) {
        return "no QUEUE pass has started every queue";
    }
    return card.finish();
}

/// Every operation takes 1 us, or never ends.
class Timing final : public nic::DmaTiming {
  public:
    void get_stuck(bool stuck) { stuck_ = stuck; }
    [[nodiscard]] std::uint64_t latency_ns(std::uint32_t /*queue*/, std::uint64_t /*chain*/,
                                           nic::DmaStep /*step*/) noexcept override {
        return stuck_ ? STUCK : kUs;
    }

  private:
    bool stuck_ = false;
};

/// The driver starts with fresh rings and four queue pairs. Then each queue gets a chain
/// whose first operation never ends.
void connect_and_get_stuck(Card& card, Timing& timing) {
    nic::checks::JudgedMachine& host = card.host();
    directed::GuestMemory& memory = card.memory();
    const std::uint32_t control = card.queues() - 1;
    constexpr std::uint16_t kPairs = 4;
    timing.get_stuck(false);
    for (std::uint32_t queue = 0; queue < card.queues(); ++queue) {
        memory.set_available(queue, 0);
        memory.set_used(queue, 0);
        if (queue != control && queue % 2 == 0) {
            memory.offer_receive(queue, 0);
        }
        host.set_host_enable(queue, false);
        host.set_ring(queue, memory.ring(queue, 0));
        host.set_host_enable(queue, true);
    }
    host.set_driver_ok(kAllFeatures);
    card.run_for(kMs);
    memory.offer_command(control, 0, directed::set_pairs(kPairs));
    host.ring_doorbell(control);
    card.run_for(kMs);
    timing.get_stuck(true);
    for (const directed::Flow flow :
         {directed::Flow::f1, directed::Flow::f2, directed::Flow::f3, directed::Flow::f6}) {
        host.receive(directed::packet(flow), host.now_ns(), 0);
    }
    for (std::uint32_t queue = 1; queue < control; queue += 2) {
        memory.offer_transmit(queue, 0, directed::numbered_frame(60, 0));
        host.ring_doorbell(queue);
    }
    memory.offer_command(control, 0, directed::add_vlan(5));
    host.ring_doorbell(control);
    card.run_for(20 * kUs);
}

/// Until both times are over other passes keep the CPU busy, so that one TIMER pass finds
/// both. The first of them comes right before the earlier time.
void serve_together(Card& card, std::uint64_t one_us, std::uint64_t other_us) {
    constexpr std::uint64_t kAheadNs = 200;
    const auto [first_us, last_us] = std::minmax(one_us, other_us);
    // The next pass that rotates takes TIMER only if nothing else is pending.
    card.choose_last(EVENT_TIMER);
    card.host().run_until((first_us * kUs) - kAheadNs);
    card.keep_pending(spec::bit(EVENT_FATAL));
    card.raise(EVENT_FATAL);
    card.host().run_until(last_us * kUs);
    card.keep_pending(0);
}

/// The host resets the card while every queue is stuck, and a pass of this event finds every
/// deadline over: nine FORCE, nine RELEASE and the whole reset step in one pass, the longest
/// one of docs/spec/firmware.md, Deadlines in numbers. A TIMER pass sweeps too.
bool reset_stuck_queues(Card& card, Timing& timing, std::uint32_t event) {
    // The time from the request to the start of the deadlines depends on the firmware. Once
    // it is known, the deadlines begin with a sweep, so they end with another one.
    constexpr int kAttempts = 4;
    constexpr std::uint64_t kAheadNs = 100;
    constexpr std::array kCommands = {spec::kForceQueue, spec::kReleaseQueue};
    nic::checks::JudgedMachine& host = card.host();
    const auto sweep_us = [&]() -> std::uint64_t {
        return card.timeline().cpu.next_sweep().value_or(0);
    };
    std::uint64_t reaction_us = 0;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        connect_and_get_stuck(card, timing);
        host.run_until((sweep_us() - reaction_us) * kUs);
        const std::uint64_t request_us = host.now_ns() / kUs;
        host.request_reset();
        card.run_for(kMs);
        const std::uint64_t deadline_us =
            card.timeline().reconciler.earliest_deadline().value_or(0);
        host.run_until((deadline_us * kUs) - kMs);
        if (event == EVENT_TIMER) {
            serve_together(card, deadline_us, sweep_us());
        } else {
            card.choose_last(event);
            // The pass reads EV_PENDING right before the timer fires, and its time behind that.
            host.run_until((deadline_us * kUs) - kAheadNs);
            for (std::uint32_t queue = 0; event == EVENT_QUEUE && queue < card.queues(); ++queue) {
                host.raise_queue(queue);
            }
            if (event == EVENT_HOST) {
                host.raise_event(event);
            }
        }
        card.run_for(kSweepNs);
        if (card.commanded_all_at_once(event, kCommands)) {
            return true;
        }
        reaction_us = deadline_us - spec::kDeadlineUs - request_us;
    }
    return false;
}

std::string stuck_queues(const Setup& setup) {
    Timing timing;
    PowerOn options;
    options.timing = &timing;
    Card card{setup, Profile::primary, options};
    card.host().allow_slow_dma();
    card.run_for(kMs);
    for (const std::uint32_t event : {EVENT_QUEUE, EVENT_HOST, EVENT_TIMER}) {
        if (!reset_stuck_queues(card, timing, event)) {
            return std::format("no pass of event {} has forced and released every queue", event);
        }
    }
    // Without a reset every queue recovers.
    connect_and_get_stuck(card, timing);
    timing.get_stuck(false);
    card.run_for(100 * kMs);
    return card.finish();
}

/// Commands wait for an old generation before their COMMIT, and for a frame behind it.
std::string waits(const Setup& setup) {
    Card card{setup, Profile::primary};
    nic::checks::JudgedMachine& host = card.host();
    card.run_for(kMs);
    host.set_driver_ok(kAllFeatures);
    card.run_for(kMs);
    const nic::reference::Limits limits = limits_of(Profile::primary);
    const ByteString vlan{kVlanAdd.begin(), kVlanAdd.end()};
    for (const ByteString& command :
         {vlan, full_mac_table(limits), largest_rss_config(limits.pairs)}) {
        host.hold_old_generation(true);
        host.post_command(command);
        card.run_for(kSweepNs);
        host.hold_old_generation(false);
        card.finish_command();
        host.receive(kFrame, host.now_ns(), kLongClassification);
        card.command(command);
    }
    // The CPU forgets the waiting execution and starts it again from the slot.
    host.hold_old_generation(true);
    host.post_command(vlan);
    card.run_for(kMs);
    host.restart_cpu(2);
    card.run_for(kMs);
    host.hold_old_generation(false);
    card.finish_command();
    card.run_for(kSweepNs);
    return card.finish();
}

/// A CPU restart after each access of the start sequence and of the passes behind it, and
/// then after each access of a command. The start causes take turns.
std::string restarts(const Setup& setup) {
    constexpr std::uint64_t kAccessesOfStart = 60;
    constexpr std::uint32_t kCauses = 3;
    Card card{setup, Profile::small};
    for (std::uint64_t access = 1; access <= kAccessesOfStart; ++access) {
        card.host().restart_cpu(2);
        card.restart_after(access, 1 + static_cast<std::uint32_t>(access % kCauses));
        card.run_for(kMs);
    }
    card.host().set_driver_ok(kAllFeatures);
    card.run_for(kMs);
    for (std::uint64_t access = 1;; ++access) {
        card.restart_after(access, 1 + static_cast<std::uint32_t>(access % kCauses));
        card.command(kVlanAdd);
        card.run_for(kMs);
        if (card.restart_is_due()) {
            break;
        }
    }
    card.cancel_restart();
    card.run_for(kSweepNs);
    return card.finish();
}

/// Without its timer an idle firmware never runs again, until the watchdog restarts it.
std::string watchdog(const Setup& setup) {
    Card card{setup, Profile::primary};
    card.run_for(kMs);
    card.host().lose_next(EVENT_TIMER);
    card.run_for(130 * kMs);
    return card.finish();
}

/// One episode of the random host, the same one that its command would play for this seed.
std::string random_episode(const Make& make, Profile profile, std::uint64_t seed,
                           std::uint64_t episode) {
    nic::random::Generator generator{seed, profile};
    // An episode depends on what those before it have drawn.
    for (std::uint64_t played = 0;; ++played) {
        const bool wanted = played == episode;
        const nic::random::Card card{.profile = profile,
                                     .make = wanted ? make : Make{nic::make_machine}};
        const nic::random::Beginning beginning = generator.begin();
        std::uint64_t left = generator.length();
        const nic::random::Played result =
            play(card, beginning,
                 [&](const nic::checks::Suite& state) -> std::optional<nic::random::Operation> {
                     return left-- == 0 ? std::nullopt : std::optional{generator.next(state)};
                 });
        if (wanted || result.state != nic::random::State::pass) {
            return result.reason;
        }
    }
}

std::string_view name(Profile profile) { return nic::random::name(profile); }

}  // namespace

std::vector<Recording> recordings(std::uint32_t part, std::uint32_t card_part) {
    std::vector<Recording> list;
    const auto add = [&](std::string name, std::function<std::string(const Setup&)> run) {
        list.push_back({std::move(name), [run = std::move(run), part, card_part](const Make& make) {
                            return run({.make = make, .part = part, .card_part = card_part});
                        }});
    };
    for (const Profile profile : {Profile::primary, Profile::small}) {
        add(std::format("events-{}", name(profile)),
            [=](const Setup& setup) { return events(setup, profile); });
        add(std::format("commands-{}", name(profile)),
            [=](const Setup& setup) { return commands(setup, profile, kAllFeatures); });
    }
    add("commands-without-features",
        [](const Setup& setup) { return commands(setup, Profile::primary, kFewestFeatures); });
    add("longest-passes", longest);
    if (part >= 2) {
        add("stuck-queues", stuck_queues);
    }
    add("waits", waits);
    add("restarts", restarts);
    add("watchdog", watchdog);
    const auto refuse = [&](std::string_view what, const PowerOn& options) {
        add(std::format("refused-{}", what),
            [=](const Setup& setup) { return refused(setup, options); });
    };
    refuse("identity", {.hw_id = 0x4E494332, .interface_version = {}});
    refuse("version", {.hw_id = {}, .interface_version = 2});
    const auto refuse_sizes = [&](std::string_view what, std::uint32_t hw_caps) {
        refuse(what, {.hw_id = {}, .interface_version = {}, .hw_caps = hw_caps});
    };
    refuse_sizes("no-pairs", 0x20100100);
    refuse_sizes("pairs", 0x20100105);
    refuse_sizes("unicast", 0x20110104);
    refuse_sizes("multicast", 0x21100104);
    constexpr std::uint64_t kSeed = 17;
    constexpr std::uint64_t kEpisodes = 3;
    for (const Profile profile : {Profile::primary, Profile::small}) {
        for (std::uint64_t episode = 0; episode < kEpisodes; ++episode) {
            add(std::format("random-{}-{}-{}", name(profile), kSeed, episode),
                [=](const Setup& setup) {
                    return random_episode(setup.make, profile, kSeed, episode);
                });
        }
    }
    return list;
}

}  // namespace rv32
