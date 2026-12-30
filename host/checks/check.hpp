#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "interface/observation.hpp"

namespace nic::checks {

struct Timeline;

/// The checks of docs/verification/plan.md that exist. Those from `acknowledge` on begin
/// with stage 2, and those from `ring` on with part 1 of stage 3.
enum class CheckId : std::uint8_t {
    harness,
    registers,
    loop,
    time,
    trace,
    host,
    restart,
    acknowledge,
    bank,
    window,
    classifier,
    ring,
    chain,
    dma,
    count,
    notify,
    queue,
    rate,
    drain,  ///< From part 2 on.
};
/// The checks of stages 1 and 2, up to `classifier`. The random host names them one by one.
inline constexpr std::uint32_t kCheckCount = 11;

[[nodiscard]] std::string_view name(CheckId check);

/// The first entry at which a rule is visibly broken.
struct Violation {
    CheckId check = CheckId::harness;
    std::string_view rule;
    std::uint64_t entry = 0;
    std::uint64_t time_ns = 0;
    std::string field;
    std::string expected;
    std::string actual;
};

/// One line. tools/nict/defects.py reads it, too.
[[nodiscard]] std::string to_string(const Violation& violation);

[[nodiscard]] std::string hex(std::uint32_t value);
/// `FATAL, LINK` for 0x81, `none` for 0.
[[nodiscard]] std::string event_names(std::uint32_t events);

/// A reader of the record. It sees the state before each entry.
class Check {
  public:
    explicit Check(CheckId id) : id_{id} {}
    Check(const Check&) = delete;
    Check& operator=(const Check&) = delete;
    Check(Check&&) = delete;
    Check& operator=(Check&&) = delete;
    virtual ~Check() = default;

    virtual void observe(const Observation& entry, const Timeline& before) = 0;
    /// Time moves on to that of `at`, so everything that was due before it has happened. For
    /// a call of the test between two entries. A check with rings does the same for each
    /// entry.
    virtual void pass_time(const Observation& /*at*/, const Timeline& /*before*/) {}

    [[nodiscard]] CheckId id() const { return id_; }
    /// How often the check had something to judge.
    [[nodiscard]] std::uint64_t samples() const { return samples_; }
    [[nodiscard]] const std::optional<Violation>& violation() const { return violation_; }
    /// While off, the check follows the record and reports nothing.
    void judge(bool on) { judging_ = on; }

  protected:
    void sampled() { ++samples_; }
    void fail(const Observation& entry, std::string_view rule, std::string_view field,
              std::string expected, std::string actual);

  private:
    CheckId id_;
    bool judging_ = true;
    std::uint64_t samples_ = 0;
    std::optional<Violation> violation_;
};

}  // namespace nic::checks
