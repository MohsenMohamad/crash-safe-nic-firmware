#pragma once

#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/coverage.hpp"
#include "host/checks/limits.hpp"
#include "host/checks/record_check.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "interface/testbench.hpp"

namespace nic::checks {

/// How a run is judged.
struct Judgement {
    /// The lowest stage that firmware and device model have.
    std::uint32_t stage = 1;
    /// Checks that are left out, for the last step of a qualification.
    std::vector<CheckId> left_out;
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
    /// What is still open: a frame, a command, an old generation or an event. Empty after
    /// the shutdown of docs/verification/plan.md.
    [[nodiscard]] std::string unfinished() const { return unfinished_work(suite_.timeline()); }

    [[nodiscard]] std::uint64_t now_ns() const override { return card_->now_ns(); }
    // A call outside its limits fails CHK-HARNESS and does not reach the card.
    void set_link(bool up, std::uint32_t rate_kbit) override {
        if (suite_.require(!up || rate_kbit >= kLowestRateKbit, "set_link",
                           "1,000,000 kbit/s or more", std::to_string(rate_kbit))) {
            card_->set_link(up, rate_kbit);
        }
    }
    void set_host_enable(std::uint32_t queue, bool enabled) override {
        card_->set_host_enable(queue, enabled);
    }
    void set_driver_ok(std::uint64_t negotiated_features) override {
        if (suite_.require(may_negotiate(negotiated_features), "set_driver_ok",
                           "offered features with CTRL_VQ, MQ and VERSION_1",
                           std::format("{:#018x}", negotiated_features))) {
            card_->set_driver_ok(negotiated_features);
        }
    }
    void request_reset() override { card_->request_reset(); }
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
    void run_until(std::uint64_t time_ns) override { card_->run_until(time_ns); }
    void close() override {
        card_->close();
        suite_.finish(tally_);
    }

  protected:
    Judged(Profile profile, const PowerOn& options, Cpu cpu, const Judgement& judgement)
        : stage_{judgement.stage},
          profile_{profile},
          suite_{profile, options, cpu, judgement.stage} {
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

    /// Shows the bank where CHK-BANK and CHK-CLASS need it.
    void before_access(const nic::Access& access, const Stimulus& card) {
        if (stage_ >= 2 && completes(access)) {
            suite_.show_bank(card);
        }
    }
    void after_access(const nic::Access& access, const Stimulus& card) {
        tally_.add(access.address, access.value, access.write);
        if (stage_ >= 2 && commits(access)) {
            suite_.show_bank(card);
        }
    }

  private:
    [[nodiscard]] static bool completes(const nic::Access& access);
    [[nodiscard]] static bool commits(const nic::Access& access);
    [[nodiscard]] static std::string unfinished_work(const Timeline& timeline);

    std::uint32_t stage_;
    Profile profile_;
    bool slow_dma_ = false;
    /// Mutable, because `active_word` is const and a wrong offset must fail the run.
    mutable Suite suite_;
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

    void run_pass() override { card().run_pass(); }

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
