#pragma once

#include <functional>
#include <memory>
#include <span>

#include "interface/firmware_port.h"
#include "interface/testbench.hpp"

namespace nic::explore {

/// A machine whose firmware state can be read and changed between two passes.
class Subject {
  public:
    Subject() = default;
    Subject(const Subject&) = delete;
    Subject& operator=(const Subject&) = delete;
    Subject(Subject&&) = delete;
    Subject& operator=(Subject&&) = delete;
    virtual ~Subject() = default;

    [[nodiscard]] virtual Machine& machine() = 0;
    /// What firmware_state() and firmware_varying_words() return.
    [[nodiscard]] virtual firmware_memory state() = 0;
    [[nodiscard]] virtual std::span<const firmware_word> words() const = 0;
};

using MakeSubject =
    std::function<std::unique_ptr<Subject>(Profile, const PowerOn&, Observer&, Scheduler&)>;

}  // namespace nic::explore
