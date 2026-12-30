#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "host/checks/bank.hpp"
#include "host/reference/command.hpp"
#include "host/reference/settings.hpp"
#include "interface/observation.hpp"

namespace nic::checks {

class DeviceView;

/// What the record does not hold: the bytes of commands and frames, the injected old
/// generation, and the content of the active bank. The bench tells it before each call
/// takes effect. The view also steps the reference model.
class HostView {
  public:
    struct Command {
        std::vector<std::uint8_t> bytes;
        std::uint64_t posted_ns = 0;
    };
    struct Frame {
        std::vector<std::uint8_t> bytes;
        std::uint64_t arrival_ns = 0;
        std::uint64_t end_ns = 0;
        /// Since the start of its classification.
        std::optional<std::uint32_t> generation;
    };

    explicit HostView(const reference::Limits& limits) : model_{limits} {}

    void post(std::span<const std::uint8_t> bytes, std::uint64_t features, std::uint64_t now_ns);
    void receive(std::span<const std::uint8_t> bytes, std::uint64_t arrival_ns,
                 std::uint64_t classify_ns);
    void hold_old_generation(bool on) { holds_next_ = on; }
    void show_bank(std::uint32_t generation, BankWords words);

    /// `committed`: the command in the slot has changed the settings already.
    void apply(const Observation& entry, const DeviceView& device, bool committed);

    /// The command in the slot.
    [[nodiscard]] const std::optional<Command>& command() const { return command_; }
    [[nodiscard]] const reference::Model& model() const { return model_; }
    /// The frames that have not ended, by their number.
    [[nodiscard]] const std::map<std::uint64_t, Frame>& frames() const { return frames_; }
    [[nodiscard]] bool holds_old_generation() const { return holds_; }

    /// The bank of this generation, if it was shown. The last few are kept, because a
    /// frame holds at most the one before the active one.
    [[nodiscard]] const Bank* bank(std::uint32_t generation) const;
    /// The words that were shown last, and how often some were shown.
    [[nodiscard]] const BankWords& words() const { return words_; }
    [[nodiscard]] std::uint64_t shown() const { return shown_; }

  private:
    struct Shown {
        std::uint32_t generation = 0;
        Bank bank;
    };

    reference::Model model_;
    std::optional<Command> command_;
    std::map<std::uint64_t, Frame> frames_;
    std::uint64_t next_frame_ = 0;
    std::vector<Shown> banks_;
    BankWords words_;
    std::uint64_t shown_ = 0;
    /// The call acts with the next entry.
    bool holds_ = false;
    bool holds_next_ = false;
};

}  // namespace nic::checks
