#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include "host/checks/check.hpp"
#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::checks {

/// Counts accesses independently of the record. The scheduler of the test feeds one,
/// and CHK-HARNESS another one. The hash covers address, value, direction and order.
class Tally {
  public:
    void add(std::uint32_t address, std::uint32_t value, bool write);
    [[nodiscard]] std::uint64_t count() const { return count_; }
    [[nodiscard]] std::uint64_t hash() const { return hash_; }
    bool operator==(const Tally&) const = default;

  private:
    std::uint64_t count_ = 0;
    std::uint64_t hash_ = 0xCBF29CE484222325;
};

/// Who makes the accesses: the firmware, or the test itself.
enum class Cpu : std::uint8_t { firmware, test };

/// CHK-HARNESS: whether the record is complete. A violation means that there is no
/// verdict, not that the product is wrong.
class RecordCheck final : public Check {
  public:
    explicit RecordCheck(Cpu cpu) : Check{CheckId::harness}, cpu_{cpu} {}

    void observe(const Observation& entry, const Timeline& before) override;
    /// Call it after the last entry, with the count of the scheduler.
    void finish(const Tally& seen);
    /// A call of the test that no host, link or hardware can make.
    void reject(std::string_view call, std::string_view expected, std::string actual);

  private:
    void check_order(const Observation& entry);
    void check_marks(const Observation& entry, Phase phase);
    void check_access(const Observation& entry, Phase phase);
    void check_told(const Observation& entry, const Timeline& before);

    Cpu cpu_;
    Tally tally_;
    std::optional<Observation> last_;
    std::optional<std::uint64_t> last_access_ns_;
    /// Generations whose bank a check needs and the bench has not shown.
    std::set<std::uint32_t> unshown_;
};

}  // namespace nic::checks
