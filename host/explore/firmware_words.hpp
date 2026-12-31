#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "host/explore/subject.hpp"
#include "interface/firmware_port.h"

namespace nic::explore {

/// The state of the firmware between two passes. The words that vary have the meaning of
/// `firmware_varying_words`, all others count with their value.
class FirmwareWords {
  public:
    /// The subject must outlive the object.
    explicit FirmwareWords(Subject& subject);

    /// How many words vary.
    [[nodiscard]] std::size_t size() const { return subject_->words().size(); }
    /// Whether the word is a time at which something is due later.
    [[nodiscard]] bool runs(std::size_t word, std::uint32_t now_us) const;
    /// Makes due what this word stands for.
    void expire(std::size_t word, std::uint32_t now_us);
    /// Gives every time the value that it has in all states with the same key.
    void settle(std::uint32_t now_us);
    /// What belongs into a key. `number` is CC_SEQ.
    void describe(std::uint32_t now_us, std::uint32_t number,
                  const std::function<void(std::uint64_t)>& add) const;

  private:
    [[nodiscard]] std::span<std::byte, sizeof(std::uint32_t)> bytes(std::size_t offset) const;
    [[nodiscard]] std::uint32_t load(std::size_t offset) const;
    void store(std::size_t offset, std::uint32_t value);
    [[nodiscard]] bool runs(const firmware_word& word, std::uint32_t now_us) const;

    Subject* subject_;
    /// For each word of the state, whether it varies.
    std::vector<bool> varies_;
};

}  // namespace nic::explore
