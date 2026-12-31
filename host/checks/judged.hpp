#pragma once

#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/coverage.hpp"
#include "host/checks/device_view.hpp"
#include "host/checks/drain_check.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/pass_view.hpp"
#include "host/checks/queue_coverage.hpp"
#include "host/checks/record_check.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::checks {

/// How a run is judged.
struct Judgement {
    /// The lowest stage that firmware and device model have.
    std::uint32_t stage = 1;
    /// The lowest part of stage 3 that both have, 0 for none.
    std::uint32_t part = 0;
    /// The lowest part of stage 3 that the device model alone has, for the rules that it keeps
    /// without the firmware. 0 stands for `part`, and a lower number than `part` does as well.
    std::uint32_t card_part = 0;
    /// Checks that are left out, for the last step of a qualification.
    std::vector<CheckId> left_out;
};

/// Tells the checks how long each operation takes, and what leaves the cable. The timing and
/// the wire of the test, if there are any, decide and get the same.
class Taps final : private DmaTiming, private Wire {
  public:
    Taps(Suite& suite, const PowerOn& options)
        : suite_{&suite}, timing_{options.timing}, wire_{options.wire} {}
    /// The options for the card.
    [[nodiscard]] PowerOn connect(PowerOn options) {
        options.timing = this;
        options.wire = this;
        return options;
    }

  private:
    [[nodiscard]] std::uint64_t latency_ns(std::uint32_t queue, std::uint64_t chain,
                                           DmaStep step) noexcept override;
    void sent(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept override;

    Suite* suite_;
    DmaTiming* timing_;
    Wire* wire_;
};

/// Everything that both kinds of card need: each call reaches the checks before the
/// card, and each access is counted.
template <typename Card>
class Judged : public Card {
  public:
    [[nodiscard]] Suite& suite() { return suite_; }
    [[nodiscard]] const Suite& suite() const { return suite_; }

    /// Closes the record and gives every violation, the earliest first. Call it once.
    std::vector<Violation> finish() {
        close();
        return suite_.violations();
    }
    /// Lets a classification take longer than the DMA latency, for a row about DMA that
    /// does not end in its normal time.
    void allow_slow_dma() { slow_dma_ = true; }
    /// What this run covered. Nothing counts if a check failed.
    [[nodiscard]] Coverage coverage() const {
        return suite_.violations().empty() ? suite_.coverage() : Coverage{};
    }
    /// The same for the bins of the queues.
    [[nodiscard]] QueueCoverage queue_coverage() const {
        return suite_.violations().empty()
                   ? suite_.queue_coverage()
                   : QueueCoverage{timeline().device.numbers().pairs, part_};
    }
    /// What is still open: a frame, a command, an old generation or an event. Empty after
    /// the shutdown of docs/verification/plan.md.
    [[nodiscard]] std::string unfinished() const { return open_work(suite_.timeline()); }

    /// The run ends with the shutdown of docs/verification/plan.md, so CHK-DRAIN judges it
    /// in `finish`. The test has stopped new work and let every deadline expire.
    void expect_shutdown() { shuts_down_ = true; }

    [[nodiscard]] std::uint64_t now_ns() const override { return card_->now_ns(); }
    // A call outside its limits fails CHK-HARNESS and does not reach the card.
    void set_link(bool up, std::uint32_t rate_kbit) override {
        if (suite_.require(!up || rate_kbit >= kLowestRateKbit, "set_link",
                           "1,000,000 kbit/s or more", std::to_string(rate_kbit))) {
            card_->set_link(up, rate_kbit);
        }
    }
    void set_host_enable(std::uint32_t queue, bool enabled) override {
        if (!enabled ||
            require_rings(1U << queue, "set_host_enable", timeline().device.driver_ok())) {
            card_->set_host_enable(queue, enabled);
            show();
        }
    }
    void set_driver_ok(std::uint64_t negotiated_features) override {
        if (suite_.require(may_negotiate(negotiated_features), "set_driver_ok",
                           "offered features with CTRL_VQ, MQ and VERSION_1",
                           std::format("{:#018x}", negotiated_features)) &&
            require_rings(enabled_queues(), "set_driver_ok", true)) {
            card_->set_driver_ok(negotiated_features);
            show();
        }
    }
    void request_reset() override {
        card_->request_reset();
        show();
    }
    void post_command(std::span<const std::uint8_t> bytes) override {
        if (suite_.require(bytes.size() >= kCommandBytes.smallest, "post_command",
                           "2 bytes or more", std::to_string(bytes.size())) &&
            suite_.require(!suite_.timeline().host.command(), "post_command", "an empty slot",
                           "the last command has no CC_DONE")) {
            suite_.post_command(bytes, now_ns());
            card_->post_command(bytes);
        }
    }
    void post_request(std::span<const std::uint8_t> bytes) override { card_->post_request(bytes); }
    std::uint64_t receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                          std::uint64_t classify_ns) override {
        if (suite_.require(bytes.size() <= kLargestFrame, "receive", "65,535 bytes or less",
                           std::to_string(bytes.size())) &&
            suite_.require(arrival_ns >= now_ns(), "receive", "an arrival that is not in the past",
                           std::format("{} at {} ns", arrival_ns, now_ns())) &&
            suite_.require(slow_dma_ || classify_ns <= longest_dma_ns(profile_), "receive",
                           "classification within the DMA latency",
                           std::format("{} ns", classify_ns))) {
            suite_.receive(bytes, arrival_ns, classify_ns);
            return card_->receive(bytes, arrival_ns, classify_ns);
        }
        return 0;
    }
    void read_config() override { card_->read_config(); }
    [[nodiscard]] std::uint32_t active_word(std::uint32_t offset) const override {
        const bool listed = suite_.timeline().device.settings().listed(offset);
        return suite_.require(listed, "active_word", "an offset that the profile lists",
                              std::format("{:#05x}", offset))
                   ? card_->active_word(offset)
                   : 0;
    }
    void set_memory(std::span<const GuestRegion> regions) override {
        if (accept(refuse_memory(regions), "set_memory")) {
            suite_.set_memory(regions, now_ns());
            card_->set_memory(regions);
            show();
        }
    }
    void set_ring(std::uint32_t queue, const RingSetup& ring) override {
        const DeviceView& device = timeline().device;
        const std::uint32_t state =
            queue < device.numbers().queues() ? device.queue_state(queue) : 0;
        if (require_queue(queue, "set_ring") &&
            suite_.require((state == spec::kDisabled || (part_ >= 2 && state == spec::kHalted)) &&
                               !device.host_enabled(queue),
                           "set_ring", "a queue at rest that the host has not enabled",
                           std::format("queue {} in state {}", queue, device.queue_state(queue))) &&
            accept(refuse_ring(ring, *timeline().rings.memory(), profile_), "set_ring")) {
            suite_.set_ring(queue, ring);
            card_->set_ring(queue, ring);
            show();
        }
    }
    void ring_doorbell(std::uint32_t queue) override {
        if (require_queue(queue, "ring_doorbell")) {
            suite_.ring_doorbell(queue, now_ns());
            card_->ring_doorbell(queue);
            show();
        }
    }
    [[nodiscard]] std::uint16_t next_fetch(std::uint32_t queue) const override {
        return card_->next_fetch(queue);
    }
    [[nodiscard]] std::uint32_t peek(std::uint32_t offset) const override {
        return card_->peek(offset);
    }
    void finish_dma(std::uint64_t chain, DmaStep step) override {
        suite_.finish_dma(chain, step, now_ns());
        card_->finish_dma(chain, step);
        show();
    }
    void expire_coalescing(std::uint32_t queue) override {
        if (require_queue(queue, "expire_coalescing")) {
            suite_.expire_coalescing(queue, now_ns());
            card_->expire_coalescing(queue);
            show();
        }
    }
    void hold_old_generation(bool on) override {
        suite_.hold_old_generation(on);
        card_->hold_old_generation(on);
    }
    void set_misuse(std::uint32_t bits) override { card_->set_misuse(bits); }
    void raise_event(std::uint32_t event) override {
        if (suite_.require(event < EVENT_COUNT && event != EVENT_QUEUE, "raise_event",
                           "0 to 7 without QUEUE", std::to_string(event))) {
            card_->raise_event(event);
        }
    }
    void raise_queue(std::uint32_t queue) override { card_->raise_queue(queue); }
    void lose_next(std::uint32_t event) override { card_->lose_next(event); }
    void restart_cpu(std::uint32_t cause) override { card_->restart_cpu(cause); }
    void run_until(std::uint64_t time_ns) override {
        if (guest_clock_) {
            suite_.step(now_ns(), time_ns);
        }
        card_->run_until(time_ns);
        show();
    }
    /// From now on a guest clock drives the card, and its steps are judged.
    void follow_guest_clock() { guest_clock_ = true; }
    void close() override {
        show();
        if (shuts_down_) {
            suite_.shut_down(*card_);
        }
        card_->close();
        suite_.finish(tally_);
    }

  protected:
    Judged(Profile profile, const PowerOn& options, Cpu cpu, const Judgement& judgement)
        : stage_{judgement.stage},
          profile_{profile},
          suite_{profile, options, cpu, judgement.stage, judgement.part, judgement.card_part},
          taps_{suite_, options},
          part_{judgement.part} {
        for (const CheckId check : judgement.left_out) {
            suite_.leave_out(check);
        }
    }
    void own(std::unique_ptr<Card> card) {
        card_ = std::move(card);
        if (stage_ >= 2) {
            suite_.show_bank(*card_);
        }
    }
    [[nodiscard]] Card& card() { return *card_; }
    [[nodiscard]] const Card& card() const { return *card_; }
    /// The options for the card. Before part 1 a card knows no chains.
    [[nodiscard]] PowerOn connected(const PowerOn& options) {
        return part_ >= 1 ? taps_.connect(options) : options;
    }
    [[nodiscard]] bool has_guest_clock() const { return guest_clock_; }
    /// Shows the registers that no entry announces.
    void show() {
        if (part_ >= 1) {
            suite_.show_registers(*card_, false);
        }
    }

    /// Shows the bank where CHK-BANK and CHK-CLASS need it.
    void before_access(const nic::Access& access, const Stimulus& card) {
        if (part_ >= 1) {
            suite_.show_registers(card, true);
        }
        if (stage_ >= 2 && completes(access)) {
            suite_.show_bank(card);
        }
    }
    void after_access(const nic::Access& access, const Stimulus& card) {
        tally_.add(access.address, access.value, access.write);
        if (stage_ >= 2 && commits(access)) {
            suite_.show_bank(card);
        }
        if (part_ >= 1) {
            suite_.show_registers(card, true);
        }
    }

  private:
    [[nodiscard]] const Timeline& timeline() const { return suite_.timeline(); }
    [[nodiscard]] bool require_queue(std::uint32_t queue, std::string_view call) {
        return suite_.require(queue < timeline().device.numbers().queues(), call,
                              "a queue that exists", std::to_string(queue));
    }
    [[nodiscard]] bool accept(const std::optional<Refusal>& refusal, std::string_view call) {
        return !refusal || suite_.require(false, call, refusal->limit, refusal->actual);
    }
    [[nodiscard]] std::uint32_t enabled_queues() const;
    /// A queue may start only if its rings are known.
    [[nodiscard]] bool require_rings(std::uint32_t queues, std::string_view call, bool starts);

    [[nodiscard]] static bool completes(const nic::Access& access);
    [[nodiscard]] static bool commits(const nic::Access& access);

    std::uint32_t stage_;
    Profile profile_;
    bool slow_dma_ = false;
    /// Mutable, because `active_word` is const and a wrong offset must fail the run.
    mutable Suite suite_;
    Taps taps_;
    std::uint32_t part_;
    bool guest_clock_ = false;
    bool shuts_down_ = false;
    Tally tally_;
    std::unique_ptr<Card> card_;
};

/// A machine whose record all checks read. It is used like the machine itself. The
/// scheduler and the observer of the test, if there are any, get every call after the
/// checks, and the scheduler gets this object as its stimulus.
class JudgedMachine final : public Judged<Machine>, private Observer, private Scheduler {
  public:
    using Make =
        std::function<std::unique_ptr<Machine>(Profile, const PowerOn&, Observer&, Scheduler&)>;
    /// `make` is `nic::make_machine`. It is an argument, so that this library needs
    /// neither the firmware nor the device model.
    JudgedMachine(Profile profile, const PowerOn& options, const Judgement& judgement,
                  const Make& make, Scheduler* scheduler = nullptr, Observer* observer = nullptr);

    void run_pass() override;
    [[nodiscard]] std::uint64_t next_due_ns() const override { return card().next_due_ns(); }

  private:
    void observe(const Observation& entry) noexcept override;
    void before(const nic::Access& access, Stimulus& stimulus) noexcept override;
    void after(const nic::Access& access, Stimulus& stimulus) noexcept override;

    Scheduler* scheduler_;
    Observer* observer_;
};

/// The same for the device alone. Only CHK-REG, CHK-CLASS and CHK-HARNESS read it.
class JudgedDevice final : public Judged<Device>, private Observer {
  public:
    using Make = std::function<std::unique_ptr<Device>(Profile, const PowerOn&, Observer&)>;
    JudgedDevice(Profile profile, const PowerOn& options, const Judgement& judgement,
                 const Make& make, Observer* observer = nullptr);

    [[nodiscard]] std::uint32_t read(std::uint32_t address) override;
    void write(std::uint32_t address, std::uint32_t value) override;

  private:
    void observe(const Observation& entry) noexcept override;

    Observer* observer_;
};

}  // namespace nic::checks
