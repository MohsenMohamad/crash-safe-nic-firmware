#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <ostream>
#include <string_view>
#include <utility>
#include <vector>

#include "host/checks/check.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"
#include "play.hpp"
#include "ring_play.hpp"
#include "tests/directed/rings.hpp"

// Changes of the record that a check must find, for the samples of rings and of the queue
// life.
namespace rehearsal {

using directed::GuestMemory;
using nic::Observation;
using nic::Observed;
using nic::checks::CheckId;
using Edit = Tamper::Edit;
using Pass = Tamper::Pass;

inline constexpr std::uint32_t kStatus = static_cast<std::uint32_t>(nic::DmaStep::status);
inline constexpr std::uint32_t kElement = static_cast<std::uint32_t>(nic::DmaStep::element);
inline constexpr std::uint32_t kIndex = static_cast<std::uint32_t>(nic::DmaStep::index);

/// Which entry a tamper aims at: the first one of this kind and address, and with this value
/// if there is one.
struct Target {
    Observed kind;
    std::uint32_t address = 0;
    std::int64_t value = -1;

    [[nodiscard]] bool matches(const Observation& entry) const {
        return entry.kind == kind && entry.address == address &&
               (value < 0 || std::cmp_equal(entry.value, value));
    }
};
inline Target at(Observed kind, std::uint32_t address = 0, std::int64_t value = -1) {
    return {.kind = kind, .address = address, .value = value};
}

using Action = std::function<void(Observation, const Pass&, GuestMemory&)>;
/// Does this with the first entry that matches, and passes on all others.
inline Edit at_first(Target target, Action action) {
    return [target, action = std::move(action), done = std::make_shared<bool>(false)](
               const Observation& entry, const Pass& pass, GuestMemory& memory) {
        if (!*done && target.matches(entry)) {
            *done = true;
            action(entry, pass, memory);
        } else {
            pass(entry);
        }
    };
}
inline Edit without(Target target) {
    return at_first(target, [](const Observation&, const Pass&, GuestMemory&) {});
}
inline Edit without_each(Target target) {
    return [target](const Observation& entry, const Pass& pass, GuestMemory&) {
        if (!target.matches(entry)) {
            pass(entry);
        }
    };
}
inline Edit with_value(Target target, std::uint32_t value) {
    return at_first(target, [value](Observation entry, const Pass& pass, GuestMemory&) {
        entry.value = value;
        pass(entry);
    });
}
inline Edit with_chain(Target target, std::uint64_t chain) {
    return at_first(target, [chain](Observation entry, const Pass& pass, GuestMemory&) {
        entry.guest = chain;
        pass(entry);
    });
}
inline Edit twice(Target target) {
    return at_first(target, [](const Observation& entry, const Pass& pass, GuestMemory&) {
        pass(entry);
        pass(entry);
    });
}
/// Another entry right behind this one, at the same time.
inline Edit followed_by(Target target, Observed kind, std::uint32_t address, std::uint32_t value,
                        std::uint64_t guest = 0) {
    return at_first(target, [=](const Observation& entry, const Pass& pass, GuestMemory&) {
        pass(entry);
        pass({.time_ns = entry.time_ns,
              .address = address,
              .value = value,
              .kind = kind,
              .guest = guest});
    });
}
/// A byte of guest memory is something else when the entry comes.
inline Edit with_byte(Target target, std::uint64_t address, std::uint8_t byte) {
    return at_first(target, [=](const Observation& entry, const Pass& pass, GuestMemory& memory) {
        memory.write(address, {byte});
        pass(entry);
    });
}

inline constexpr std::string_view kNoDefect;

struct Sample {
    std::string_view name;
    CheckId check;
    std::string_view rule;
    Edit tamper = nullptr;
    std::string_view defect = kNoDefect;
    friend void PrintTo(const Sample& each, std::ostream* out) { *out << each.name; }
};

/// The check fails by this rule, and no other one fails at an earlier entry.
inline void expect_found(const std::vector<nic::checks::Violation>& found, CheckId check,
                         std::string_view rule) {
    ASSERT_FALSE(found.empty());
    EXPECT_TRUE(std::ranges::any_of(found, [&](const nic::checks::Violation& violation) {
        return violation.check == check && violation.rule == rule &&
               violation.entry == found.front().entry;
    })) << lines_of(found);
}

}  // namespace rehearsal
