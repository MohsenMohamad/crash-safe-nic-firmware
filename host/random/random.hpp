#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

namespace nic::random {

/// The only source of chance: xoshiro256** 1.0, filled by SplitMix64. Both are published
/// by Blackman and Vigna. The distributions of the standard library give other values in
/// other libraries, so none of them is used.
///
/// Take one number per statement. The order in which the arguments of a call are
/// evaluated differs between compilers, and with it the sequence.
class Random {
  public:
    explicit Random(std::uint64_t seed);

    std::uint64_t next();
    /// 0 to `end` - 1, each equally often. `end` is not 0.
    std::uint64_t below(std::uint64_t end);
    /// `first` to `last`, both included.
    std::uint64_t between(std::uint64_t first, std::uint64_t last);
    bool percent(std::uint32_t chance) { return below(100) < chance; }
    std::uint8_t byte() { return static_cast<std::uint8_t>(next() >> 56U); }
    std::uint32_t word() { return static_cast<std::uint32_t>(next() >> 32U); }

    template <typename Item, std::size_t Size>
    const Item& pick(std::span<const Item, Size> items) {
        return items[below(items.size())];
    }
    template <typename Item, std::size_t Size>
    const Item& pick(const std::array<Item, Size>& items) {
        return pick(std::span<const Item, Size>{items});
    }

    template <typename Item>
    struct Weighted {
        Item item;
        std::uint32_t weight = 0;
    };
    /// One of the items, as often as its weight says. The sum is not 0.
    template <typename Item>
    Item weighted(std::span<const Weighted<Item>> items) {
        std::uint64_t sum = 0;
        for (const auto& [item, weight] : items) {
            sum += weight;
        }
        std::uint64_t left = below(sum);
        for (const auto& [item, weight] : items) {
            if (left < weight) {
                return item;
            }
            left -= weight;
        }
        std::unreachable();
    }

  private:
    std::array<std::uint64_t, 4> state_{};
};

}  // namespace nic::random
