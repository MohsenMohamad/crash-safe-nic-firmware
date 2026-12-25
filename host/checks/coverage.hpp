#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "host/checks/pass_view.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

/// The bins X-01 and X-03 and the minimum activity of docs/verification/plan.md, as far
/// as stage 2 has them. Each name exists from the start, with count 0.
class Coverage {
  public:
    Coverage();

    void observe(const Observation& entry, const Timeline& before);
    /// Adds the counts of an episode in which every check passed.
    void add(const Coverage& episode);

    /// `X-01 VLAN_ADD, wrong length` and 38 more. `X-03 unicast, capacity - 1` and 9 more.
    [[nodiscard]] const std::map<std::string, std::uint64_t>& bins() const { return bins_; }
    /// `accepted commands`, `rejected commands`, `drops with LENGTH` and so on.
    [[nodiscard]] const std::map<std::string, std::uint64_t>& activity() const { return activity_; }

    /// The bins with count 0.
    [[nodiscard]] std::vector<std::string> empty_bins() const;
    /// The activity below the minimum of the qualification set.
    [[nodiscard]] std::vector<std::string> below_minimum() const;

  private:
    void count_command(const Timeline& before);
    void count_fill(const Timeline& before);

    std::map<std::string, std::uint64_t> bins_;
    std::map<std::string, std::uint64_t> activity_;
};

}  // namespace nic::checks
