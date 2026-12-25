#include "steps.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <vector>

#include "generator.hpp"
#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"
#include "script.hpp"

namespace script {

namespace spec = nic::checks::spec;

std::vector<Read> levels_of(std::uint32_t event) {
    switch (event) {
        case EVENT_FATAL:
            return {{REG_ERR_STICKY, 0}};
        case EVENT_HOST:
            return {{REG_HOST_STATE, 0}};
        case EVENT_QUEUE:
            return {{0x200, 0}, {0x208, 0}};
        case EVENT_CTRL:
            return {{REG_CC_STATE, 0}, {REG_CC_SEQ, 0}};
        case EVENT_TABLE:
            return {{REG_TBL_OLDEST, 0}, {REG_TBL_GEN, 0}};
        case EVENT_MBOX:
            return {{REG_MB_STATE, 0}};
        case EVENT_LINK:
            return {{REG_LINK_STATE, 1}, {REG_LINK_RATE, 10'000'000}};
        default:
            return {};
    }
}

Script woken_by(const std::vector<std::uint32_t>& raised) {
    Generator g;
    g.clear_start();
    std::uint32_t events = 0;
    for (const std::uint32_t event : raised) {
        events |= 1U << event;
        event == EVENT_QUEUE ? g.raise_queue(0) : g.raise(event);
    }
    g.record().wake(events);
    return g.record();
}

std::uint64_t clear(Script& s, std::uint32_t event) {
    if (event == EVENT_QUEUE) {
        s.read(REG_QUEUE_PENDING, 1);
        return s.write(REG_QUEUE_PENDING, 1);
    }
    return s.clear(event);
}

void trace_event(Script& s, std::uint32_t event) {
    s.write_at(0x40031020, s.pass_time());
    s.write_at(0x40031024, 0xFF02 | (event << 16U));
    s.write_at(0x40030FFC, 5);
}

void finish_handler(Script& s, std::uint32_t event) {
    if (event == EVENT_FATAL || event == EVENT_HOST || event == EVENT_LINK) {
        trace_event(s, event);
    }
    s.end_pass();
}

void serve(Script& s, std::uint32_t event) {
    clear(s, event);
    for (const Read& level : levels_of(event)) {
        s.read(level.offset, level.value);
    }
    finish_handler(s, event);
}

Script at_the_sweep(const std::function<void(Generator&)>& prepare, std::uint32_t pending) {
    Generator g;
    g.clear_start();
    prepare(g);
    g.run_until(9'900'000);
    Script s = g.record();
    s.move_to(10'000'000);
    s.level(REG_TIMER_ON, 0);
    s.pending(EVENT_TIMER);
    s.wake(pending);
    s.clear(EVENT_TIMER);
    return s;
}

std::vector<Read> sweep_levels() {
    std::vector<Read> levels = {
        {REG_ERR_STICKY, 0}, {REG_HOST_STATE, 0}, {REG_CC_STATE, 0},
        {REG_CC_SEQ, 0},     {REG_TBL_OLDEST, 0}, {REG_TBL_GEN, 0},
        {REG_MB_STATE, 0},   {REG_LINK_STATE, 1}, {REG_LINK_RATE, 10'000'000}};
    for (std::uint32_t queue = 0; queue < 9; ++queue) {
        levels.push_back({0x200 + (queue * 0x40), 0});
        levels.push_back({0x208 + (queue * 0x40), 0});
    }
    return levels;
}

void sweep(Script& s) {
    for (const Read& level : sweep_levels()) {
        s.read(level.offset, level.value);
    }
}

std::uint64_t arm_and_end(Script& s, std::uint32_t compare) {
    s.write(REG_TIMER_CMP, compare);
    s.write(REG_TIMER_ON, 1);
    return s.end_pass();
}

std::vector<Step> start_steps() {
    const auto read = [](std::uint32_t address, std::uint32_t value) {
        return Step{.address = address, .value = value, .write = false};
    };
    const auto write = [](std::uint32_t address, std::uint32_t value) {
        return Step{.address = address, .value = value, .write = true};
    };
    return {read(0x40000000, 0x4E494331),
            read(spec::reg(REG_HW_CAPS), 0x20100104),
            read(spec::reg(REG_TIME_US), 0),
            read(0x40030FF8, 0x12345678),
            write(0x40030FFC, 0),
            write(0x40030FF8, 0x54524143),
            read(spec::reg(REG_START_CAUSE), 0),
            write(0x40031000, 0),
            write(0x40031004, 0x0000FF01),
            write(0x40030FFC, 1),
            write(spec::reg(REG_FEAT_OFFER_LOW), 0x00CF0020),
            write(spec::reg(REG_FEAT_OFFER_HIGH), 0x10200001),
            write(spec::reg(REG_TIMER_CMP), 10'000),
            write(spec::reg(REG_TIMER_ON), 1),
            write(spec::reg(REG_FW_STATE), 1)};
}

Script started(const std::vector<Step>& steps) {
    Script s;
    s.start(0);
    for (const Step& step : steps) {
        if (step.write) {
            s.write_at(step.address, step.value);
        } else if (step.address == spec::reg(REG_TIME_US)) {
            s.time();
        } else {
            s.read_at(step.address, step.value);
        }
    }
    return s;
}

void first_pass(Script& s) {
    s.begin_pass(0xDF);
    s.clear(EVENT_FATAL);
    s.read(REG_ERR_STICKY, 0);
    s.write_at(0x40031008, s.pass_time());
    s.write_at(0x4003100C, 0x0000FF02);
    s.write_at(0x40030FFC, 2);
    s.end_pass();
}

std::vector<Step>::iterator write_to(std::vector<Step>& steps, std::uint32_t address) {
    return std::ranges::find_if(
        steps, [&](const Step& step) { return step.write && step.address == address; });
}

}  // namespace script
