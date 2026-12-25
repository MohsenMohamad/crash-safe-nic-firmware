#include "host/checks/settings_view.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include "host/checks/spec.hpp"
#include "interface/settings.h"

namespace nic::checks {
namespace {

constexpr std::uint32_t kWord = 4;
constexpr std::uint32_t kWindowEnd = SET_MULTICAST + (32 * SET_FILTER_STRIDE);
constexpr std::uint32_t kKeyBytes = 40;
constexpr std::uint32_t kTableBytes = 128;
constexpr std::uint32_t kVlanBytes = 512;

/// The bits that the table names. The others are reserved, so they read 0.
constexpr std::uint32_t named_bits(std::uint32_t offset) {
    constexpr std::uint32_t kBytes4And5 = 0x0000FFFF;
    switch (offset) {
        case SET_RX_MODE:
            return 0x0000000F;
        case SET_MAC_HIGH:
            return kBytes4And5;
        case SET_RSS:
            return 0xFFFFFF01;
        default:
            return offset >= SET_UNICAST && offset % SET_FILTER_STRIDE == SET_FILTER_HIGH
                       ? kBytes4And5
                       : 0xFFFFFFFF;
    }
}

}  // namespace

std::vector<std::uint32_t> settings_offsets(const spec::Numbers& numbers) {
    std::vector<std::uint32_t> offsets;
    const auto add = [&](std::uint32_t first, std::uint32_t bytes) {
        for (std::uint32_t offset = first; offset < first + bytes; offset += kWord) {
            offsets.push_back(offset);
        }
    };
    add(SET_RX_MODE, SET_RSS_KEY + kKeyBytes);
    add(SET_COALESCING, 2 * numbers.pairs * SET_COALESCING_STRIDE);
    add(SET_RSS_TABLE, kTableBytes);
    add(SET_VLAN, kVlanBytes);
    add(SET_UNICAST, numbers.unicast * SET_FILTER_STRIDE);
    add(SET_MULTICAST, numbers.multicast * SET_FILTER_STRIDE);
    return offsets;
}

SettingsView::SettingsView(const spec::Numbers& numbers)
    : numbers_{numbers}, active_(kWindowEnd / kWord), shadow_(kWindowEnd / kWord) {
    for (const std::uint32_t offset : settings_offsets(numbers)) {
        active_[offset / kWord].listed = true;
    }
    reset(active_);
    active_[SET_MAC_LOW / kWord].value = 0x43494E02;
    active_[SET_MAC_HIGH / kWord].value = 0x00000100;
    std::ranges::copy(active_, shadow_.begin());
}

bool SettingsView::listed(std::uint32_t offset) const {
    return offset % kWord == 0 && offset < kWindowEnd && active_[offset / kWord].listed;
}

std::optional<std::uint32_t> SettingsView::window(std::uint32_t offset) const {
    return listed(offset) ? (open_ ? shadow_ : active_)[offset / kWord].value : std::nullopt;
}

std::optional<std::uint32_t> SettingsView::active(std::uint32_t offset) const {
    return listed(offset) ? active_[offset / kWord].value : std::nullopt;
}

/// The reset values. Only the settings among them are sure, and the MAC address stays.
void SettingsView::reset(Bank& bank) const {
    for (std::uint32_t offset = 0; offset < kWindowEnd; offset += kWord) {
        if (offset != SET_MAC_LOW && offset != SET_MAC_HIGH) {
            bank[offset / kWord].value = offset == SET_PAIRS ? 1 : 0;
        }
    }
    forget_unused(bank);
}

void SettingsView::forget_unused(Bank& bank) const {
    const auto forget = [&](std::uint32_t first, std::uint32_t end) {
        for (std::uint32_t offset = first; offset < end; offset += kWord) {
            bank[offset / kWord].value.reset();
        }
    };
    const auto filter = [&](std::uint32_t count, std::uint32_t base, std::uint32_t capacity) {
        const std::uint32_t used = std::min(bank[count / kWord].value.value_or(0), capacity);
        forget(base + (used * SET_FILTER_STRIDE), base + (capacity * SET_FILTER_STRIDE));
    };
    filter(SET_UNICAST_COUNT, SET_UNICAST, numbers_.unicast);
    filter(SET_MULTICAST_COUNT, SET_MULTICAST, numbers_.multicast);
    const std::uint32_t rss = bank[SET_RSS / kWord].value.value_or(0);
    const bool on = (rss & 1U) != 0;
    if (!on) {
        forget(SET_HASH_TYPES, SET_RSS_KEY + kKeyBytes);
    }
    // A word counts only if each of its bytes is an entry up to the mask.
    const std::uint32_t entries = on ? std::min(((rss >> 8U) & 0xFFU) + 1, kTableBytes) : 0;
    forget(SET_RSS_TABLE + (entries / kWord * kWord), SET_RSS_TABLE + kTableBytes);
}

void SettingsView::begin() {
    shadow_ = active_;
    forget_unused(shadow_);
    open_ = true;
}

void SettingsView::write(std::uint32_t offset, std::uint32_t value) {
    if (open_ && listed(offset)) {
        shadow_[offset / kWord].value = value & named_bits(offset);
    }
}

void SettingsView::defaults() { reset(shadow_); }

void SettingsView::commit() {
    active_ = shadow_;
    forget_unused(active_);
    open_ = false;
}

void SettingsView::learn(std::uint32_t offset, std::uint32_t value) {
    if (listed(offset) && !window(offset)) {
        (open_ ? shadow_ : active_)[offset / kWord].value = value;
    }
}

}  // namespace nic::checks
