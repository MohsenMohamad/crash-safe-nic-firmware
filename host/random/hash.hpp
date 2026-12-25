#pragma once

#include <cstdint>

namespace nic::random {

/// Shows whether two runs did the same. It is no protection against a person.
class Hash {
  public:
    void add(std::uint64_t value) {
        value_ = (value_ ^ value) * 0x9FB21C651E98DF25;
        value_ ^= value_ >> 32U;
    }
    [[nodiscard]] std::uint64_t value() const { return value_; }

  private:
    std::uint64_t value_ = 0xCBF29CE484222325;
};

}  // namespace nic::random
