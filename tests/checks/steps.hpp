#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include "generator.hpp"
#include "script.hpp"

/// Pieces of a pass or a start sequence, for records in which one of them is wrong.
namespace script {

struct Read {
    std::uint32_t offset;
    std::uint32_t value;
};

/// The levels of an event after the clear start. QUEUE has those of queue 0.
[[nodiscard]] std::vector<Read> levels_of(std::uint32_t event);

/// A clear start, then the raised events, then the begin of the next pass, which is
/// run 9.
[[nodiscard]] Script woken_by(const std::vector<std::uint32_t>& raised);
/// Clears the event as after `woken_by`, QUEUE with queue 0.
std::uint64_t clear(Script& s, std::uint32_t event);
/// Record 4 of the trace.
void trace_event(Script& s, std::uint32_t event);
/// The trace, if the event has a record, and the end of the pass.
void finish_handler(Script& s, std::uint32_t event);
/// A whole pass for the event, without its begin.
void serve(Script& s, std::uint32_t event);

/// The CPU waits for the first sweep, which is due at 10 ms. `prepare` places what
/// happens after the clear start. The TIMER pass is open and has served.
[[nodiscard]] Script at_the_sweep(const std::function<void(Generator&)>& prepare,
                                  std::uint32_t pending = 0x20);
/// What a sweep reads after the clear start, 27 registers.
[[nodiscard]] std::vector<Read> sweep_levels();
/// Reads all of `sweep_levels`.
void sweep(Script& s);
std::uint64_t arm_and_end(Script& s, std::uint32_t compare = 20'000);

/// The accesses of a start sequence. An access with TIME_US takes its value from the
/// record.
struct Step {
    std::uint32_t address;
    std::uint32_t value;
    bool write;
};
/// The first start sequence of the clear start.
[[nodiscard]] std::vector<Step> start_steps();
/// Power-on and these steps.
[[nodiscard]] Script started(const std::vector<Step>& steps);
/// The FATAL pass behind it, up to the end.
void first_pass(Script& s);
/// The place of the first write to this address.
[[nodiscard]] std::vector<Step>::iterator write_to(std::vector<Step>& steps, std::uint32_t address);

}  // namespace script
