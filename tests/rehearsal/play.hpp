#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "card.hpp"
#include "host/checks/check.hpp"
#include "host/checks/judged.hpp"
#include "interface/testbench.hpp"

namespace rehearsal {

inline constexpr std::uint64_t kAllFeatures = 0x10200001'00CF0020;

/// Every violation, one line each.
[[nodiscard]] std::string lines_of(const std::vector<nic::checks::Violation>& violations);

/// The stand-ins under every check, with DRIVER_OK and an empty slot.
class Play final : public nic::Scheduler {
  public:
    explicit Play(const Habits& habits, const nic::PowerOn& options = {},
                  nic::Profile profile = nic::Profile::primary,
                  std::uint64_t features = kAllFeatures);

    [[nodiscard]] nic::checks::JudgedMachine& card() { return *card_; }

    /// Posts the command and runs until its CC_DONE, or for 40 ms at most.
    void command(const std::vector<std::uint8_t>& bytes);
    /// A frame that arrives now and ends at once.
    void frame(const std::vector<std::uint8_t>& bytes);
    void run_for(std::uint64_t time_ns);
    /// Closes the record. Returns every violation.
    [[nodiscard]] std::vector<nic::checks::Violation> finish();

  private:
    void before(const nic::Access& /*access*/, nic::Stimulus& /*stimulus*/) noexcept override {}
    void after(const nic::Access& /*access*/, nic::Stimulus& /*stimulus*/) noexcept override {}

    std::unique_ptr<nic::checks::JudgedMachine> card_;
};

}  // namespace rehearsal
