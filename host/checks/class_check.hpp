#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/host_view.hpp"
#include "host/checks/pass_view.hpp"
#include "host/reference/classifier.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

/// CHK-CLASS: the outcome of each frame, computed again from its bytes, from the link
/// state and the features at the start of its classification, and from the content of
/// the bank that it held (RXC-01). It judges the classifier. A bank that no command
/// allows belongs to CHK-BANK, and its frames are not judged. With rings it also follows
/// CTL-17 to the end: behind the status byte of a command no frame of an older generation
/// reaches a buffer.
class ClassCheck final : public Check {
  public:
    ClassCheck() : Check{CheckId::classifier} {}

    void observe(const Observation& entry, const Timeline& before) override;

    /// The outcomes that were judged, by the value of `classify_end`.
    [[nodiscard]] const std::map<std::uint32_t, std::uint64_t>& outcomes() const {
        return outcomes_;
    }

  private:
    struct Open {
        std::uint32_t generation = 0;
        reference::Conditions conditions;
    };
    /// A frame that ended before its bank was shown.
    struct Ended {
        Observation end;
        HostView::Frame frame;
        Open open;
    };

    [[nodiscard]] bool judge_frame(const Ended& ended, const Timeline& before);
    void follow_frame(const Observation& entry, const Timeline& before);
    void check_delivery(const Observation& entry, const Timeline& before);

    std::map<std::uint32_t, Open> open_;
    std::vector<Ended> ended_;
    /// The generation at the last CC_DONE, and as soon as the host can see its status.
    std::optional<std::uint32_t> completing_;
    std::optional<std::uint32_t> completed_;
    std::map<std::uint32_t, std::uint64_t> outcomes_;
};

}  // namespace nic::checks
