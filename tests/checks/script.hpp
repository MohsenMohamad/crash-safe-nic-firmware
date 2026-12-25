#pragma once

#include <cstdint>
#include <functional>
#include <string_view>
#include <utility>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/record_check.hpp"
#include "host/checks/spec.hpp"
#include "host/checks/suite.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

/// Records that are written by hand, entry by entry.
namespace script {

/// Numbers the entries and moves time by 100 ns after each access. Every function
/// that adds an entry returns its number.
class Script {
  public:
    explicit Script(std::uint32_t first_time_us = 0) : first_time_us_{first_time_us} {}

    std::uint64_t add(nic::Observed kind, std::uint32_t address = 0, std::uint32_t value = 0);
    std::uint64_t read(std::uint32_t offset, std::uint32_t value);
    std::uint64_t write(std::uint32_t offset, std::uint32_t value);
    /// By address, for everything that is not a register.
    std::uint64_t read_at(std::uint32_t address, std::uint32_t value);
    std::uint64_t write_at(std::uint32_t address, std::uint32_t value);
    /// Reads TIME_US with its right value.
    std::uint64_t time();

    // What happens now, before the next access.
    std::uint64_t level(std::uint32_t offset, std::uint32_t value);
    std::uint64_t pending(std::uint32_t event);
    std::uint64_t pending_queue(std::uint32_t queue);
    std::uint64_t start(std::uint32_t cause);

    /// The same in the instant of the last access, after it took effect.
    class AtLastAccess {
      public:
        explicit AtLastAccess(Script& script) : script_{script} {
            script_.now_ns_ -= nic::checks::spec::kAccessNs;
        }
        AtLastAccess(const AtLastAccess&) = delete;
        AtLastAccess& operator=(const AtLastAccess&) = delete;
        AtLastAccess(AtLastAccess&&) = delete;
        AtLastAccess& operator=(AtLastAccess&&) = delete;
        ~AtLastAccess() { script_.now_ns_ += nic::checks::spec::kAccessNs; }
        Script* operator->() { return &script_; }

      private:
        Script& script_;
    };
    AtLastAccess at_last_access() { return AtLastAccess{*this}; }

    /// End of the wait, start of a pass, TIME_US and EV_PENDING.
    void wake(std::uint32_t events);
    void begin_pass(std::uint32_t events);
    std::uint64_t clear(std::uint32_t event);
    std::uint64_t feed();
    /// Feeds and ends the pass.
    std::uint64_t end_pass();
    void close();
    /// A call that the bench makes for the checks right before the next entry.
    void tell(std::function<void(nic::checks::Suite&)> call) {
        calls_.emplace_back(next_number(), std::move(call));
    }

    void move_to(std::uint64_t time_ns) { now_ns_ = time_ns; }
    [[nodiscard]] std::uint64_t now_ns() const { return now_ns_; }
    [[nodiscard]] std::uint32_t now_us() const {
        return first_time_us_ + static_cast<std::uint32_t>(now_ns_ / nic::checks::spec::kNsPerUs);
    }
    /// The value of the last `time()`.
    [[nodiscard]] std::uint32_t pass_time() const { return pass_time_; }
    [[nodiscard]] std::uint64_t next_number() const { return entries_.size(); }
    [[nodiscard]] std::vector<nic::Observation>& entries() { return entries_; }
    [[nodiscard]] const std::vector<nic::Observation>& entries() const { return entries_; }
    /// The entries, and before each one the calls that belong there.
    void play(nic::checks::Suite& suite) const;

  private:
    std::uint32_t first_time_us_;
    std::uint32_t pass_time_ = 0;
    std::uint64_t now_ns_ = 0;
    std::vector<nic::Observation> entries_;
    std::vector<std::pair<std::uint64_t, std::function<void(nic::checks::Suite&)>>> calls_;
};

/// How a record is judged.
struct Setting {
    nic::Profile profile = nic::Profile::primary;
    nic::PowerOn options;
    nic::checks::Cpu cpu = nic::checks::Cpu::firmware;
    bool limit_lost_events = true;
    std::uint32_t stage = 1;
};

[[nodiscard]] nic::checks::Tally tally_of(const std::vector<nic::Observation>& entries);

/// Runs all checks over the record and expects no violation.
void expect_pass(const Script& record, const Setting& setting = {});

/// Expects that this check fails first, by this rule at this entry, and that no
/// other check fails at the same entry, unless the record itself is broken.
void expect_fail(const Script& record, nic::checks::CheckId check, std::string_view rule,
                 std::uint64_t entry, const Setting& setting = {});

}  // namespace script
