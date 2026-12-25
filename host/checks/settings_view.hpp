#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "host/checks/spec.hpp"

namespace nic::checks {

/// Every offset of the settings window that a card with these sizes has.
[[nodiscard]] std::vector<std::uint32_t> settings_offsets(const spec::Numbers& numbers);

/// Both settings banks as they follow from the writes, by docs/spec/device-interface.md.
/// A word that is no setting at the moment may hold anything after a copy or a swap,
/// so it has no value until it is read or written.
class SettingsView {
  public:
    explicit SettingsView(const spec::Numbers& numbers);

    [[nodiscard]] bool listed(std::uint32_t offset) const;
    /// Whether a transaction is open.
    [[nodiscard]] bool open() const { return open_; }
    /// What the window shows, and what packets use.
    [[nodiscard]] std::optional<std::uint32_t> window(std::uint32_t offset) const;
    [[nodiscard]] std::optional<std::uint32_t> active(std::uint32_t offset) const;

    void begin();
    void write(std::uint32_t offset, std::uint32_t value);
    void defaults();
    void commit();
    void discard() { open_ = false; }
    /// The first read of a word without a value tells it.
    void learn(std::uint32_t offset, std::uint32_t value);

  private:
    struct Word {
        bool listed = false;
        std::optional<std::uint32_t> value;
    };
    using Bank = std::vector<Word>;

    void reset(Bank& bank) const;
    /// Takes the value of every word that is no setting.
    void forget_unused(Bank& bank) const;

    spec::Numbers numbers_;
    Bank active_;
    Bank shadow_;
    bool open_ = false;
};

}  // namespace nic::checks
