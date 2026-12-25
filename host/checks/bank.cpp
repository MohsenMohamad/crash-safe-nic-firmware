#include "host/checks/bank.hpp"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/settings_view.hpp"
#include "host/checks/spec.hpp"
#include "host/reference/settings.hpp"
#include "interface/settings.h"
#include "interface/testbench.hpp"

namespace nic::checks {
namespace {

constexpr std::uint32_t kWord = 4;
constexpr std::uint32_t kBankBytes = 0x580;
constexpr std::uint32_t kVlanWords = 128;
constexpr std::uint32_t kLargestMask = 127;

class Decoder {
  public:
    Decoder(std::span<const std::uint32_t> words, const reference::Limits& limits)
        : words_{words}, limits_{limits} {}

    [[nodiscard]] Bank decode() && {
        reference::Settings& settings = bank_.settings;
        const std::uint32_t mode = word(SET_RX_MODE);
        require(mode <= 0xF, "RX_MODE", "bits 0 to 3", mode);
        settings.promiscuous = (mode & 1U) != 0;
        settings.all_multicast = (mode & 2U) != 0;
        settings.unicast_overflow = (mode & 4U) != 0;
        settings.multicast_overflow = (mode & 8U) != 0;
        settings.pairs = word(SET_PAIRS);
        require(settings.pairs >= 1 && settings.pairs <= limits_.pairs, "PAIRS",
                std::format("1 to {}", limits_.pairs), settings.pairs);
        settings.mac = address(SET_MAC_LOW, "MAC address");
        settings.unicast = list(SET_UNICAST_COUNT, SET_UNICAST, limits_.unicast, "unicast");
        settings.multicast =
            list(SET_MULTICAST_COUNT, SET_MULTICAST, limits_.multicast, "multicast");
        for (std::uint32_t i = 0; i < kVlanWords * 32; ++i) {
            if ((word(SET_VLAN + (i / 32 * kWord)) & (1U << (i % 32))) != 0) {
                settings.vlans.insert(i);
            }
        }
        for (std::uint32_t queue = 0; queue < 2 * limits_.pairs; ++queue) {
            const std::uint32_t place = SET_COALESCING + (queue * SET_COALESCING_STRIDE);
            settings.coalescing[queue] = {.packets = word(place + SET_MAX_PACKETS),
                                          .usecs = word(place + SET_MAX_USECS)};
        }
        decode_rss();
        return std::move(bank_);
    }

  private:
    [[nodiscard]] std::uint32_t word(std::uint32_t offset) const { return words_[offset / kWord]; }
    [[nodiscard]] std::uint8_t byte(std::uint32_t offset) const {
        return static_cast<std::uint8_t>(word(offset / kWord * kWord) >> (offset % kWord * 8));
    }

    void require(bool legal, std::string field, std::string expected, std::uint32_t actual) {
        if (!legal && !bank_.problem) {
            bank_.problem = Bank::Problem{
                .field = std::move(field), .expected = std::move(expected), .actual = hex(actual)};
        }
    }

    [[nodiscard]] reference::Address address(std::uint32_t offset, const std::string& field) {
        reference::Address address{};
        for (std::uint32_t i = 0; i < address.size(); ++i) {
            address.at(i) = byte(offset + i);
        }
        const std::uint32_t high = word(offset + kWord);
        require(high <= 0xFFFF, field, "two bytes in the second word", high);
        return address;
    }

    [[nodiscard]] std::vector<reference::Address> list(std::uint32_t count_offset,
                                                       std::uint32_t base, std::uint32_t capacity,
                                                       const std::string& name) {
        const std::uint32_t count = word(count_offset);
        require(count <= capacity, name + " count", std::format("0 to {}", capacity), count);
        std::vector<reference::Address> entries;
        entries.reserve(std::min(count, capacity));
        for (std::uint32_t i = 0; i < std::min(count, capacity); ++i) {
            entries.push_back(
                address(base + (i * SET_FILTER_STRIDE), std::format("{} entry {}", name, i)));
        }
        return entries;
    }

    void decode_rss() {
        const std::uint32_t control = word(SET_RSS);
        if ((control & 1U) == 0) {
            return;
        }
        reference::Rss rss;
        const std::uint32_t mask = (control >> 8U) & 0xFFU;
        rss.unclassified = control >> 16U;
        require((control & 0xFEU) == 0, "RSS", "bits 1 to 7 are 0", control);
        require(std::has_single_bit(mask + 1) && mask <= kLargestMask, "RSS mask",
                "a power of two, less 1, up to 127", mask);
        require(rss.unclassified < limits_.pairs, "RSS unclassified queue pair",
                std::format("below {}", limits_.pairs), rss.unclassified);
        const std::uint32_t types = word(SET_HASH_TYPES);
        require(types < (1U << reference::kHashTypes), "RSS hash types", "bits 0 to 5", types);
        for (std::uint32_t type = 0; type < reference::kHashTypes; ++type) {
            if ((types & (1U << type)) != 0) {
                rss.types.insert(static_cast<reference::HashType>(type));
            }
        }
        for (std::uint32_t i = 0; i < rss.key.size(); ++i) {
            rss.key.at(i) = byte(SET_RSS_KEY + i);
        }
        for (std::uint32_t i = 0; i <= std::min(mask, kLargestMask); ++i) {
            rss.table.push_back(byte(SET_RSS_TABLE + i));
            require(rss.table.back() < limits_.pairs, std::format("RSS table entry {}", i),
                    std::format("below {}", limits_.pairs), rss.table.back());
        }
        bank_.settings.rss = std::move(rss);
    }

    std::span<const std::uint32_t> words_;
    reference::Limits limits_;
    Bank bank_;
};

}  // namespace

BankWords read_bank(const Stimulus& card, const spec::Numbers& numbers) {
    BankWords words(kBankBytes / kWord);
    for (const std::uint32_t offset : settings_offsets(numbers)) {
        words[offset / kWord] = card.active_word(offset);
    }
    return words;
}

Bank decode(const BankWords& words, const reference::Limits& limits) {
    return Decoder{words, limits}.decode();
}

}  // namespace nic::checks
