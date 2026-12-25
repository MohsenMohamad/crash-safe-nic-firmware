#include "driver.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <vector>

#include "bench.hpp"
#include "host/checks/check.hpp"
#include "host/checks/settings_view.hpp"
#include "host/checks/spec.hpp"
#include "interface/registers.h"
#include "traffic.hpp"

namespace directed {

namespace spec = nic::checks::spec;
using nic::checks::CheckId;

Driver::Driver(const Setup& setup) : bench_{setup.options, setup.profile} {
    bench_.clear_start();
    card().run_until(kMillisecond);
    if (setup.features) {
        card().set_driver_ok(*setup.features);
    }
    bench_.drain();
}

std::uint32_t Driver::command(const Bytes& bytes) {
    constexpr std::uint64_t kPatience = 40 * kMillisecond;
    const std::size_t before = bench_.answers().size();
    const std::uint64_t end_ns = card().now_ns() + kPatience;
    card().post_command(bytes);
    while (bench_.answers().size() == before) {
        if (card().now_ns() > end_ns) {
            ADD_FAILURE() << "no CC_DONE within 40 ms";
            return 0xFFFFFFFF;
        }
        card().run_pass();
    }
    bench_.drain();
    return bench_.answers().back() >> 16U;
}

std::vector<std::uint32_t> Driver::commands(const std::vector<Bytes>& list) {
    std::vector<std::uint32_t> statuses;
    statuses.reserve(list.size());
    for (const Bytes& bytes : list) {
        statuses.push_back(command(bytes));
    }
    return statuses;
}

void Driver::prepare(const std::vector<Bytes>& list) {
    EXPECT_EQ(commands(list), std::vector(list.size(), kOk)) << "the setup of the row";
}

std::uint32_t Driver::frame(const Bytes& bytes) {
    frames_ = true;
    const std::uint64_t number = card().receive(bytes, card().now_ns(), 0);
    run_for(kMicrosecond);
    const auto outcome = bench_.outcome(number);
    EXPECT_TRUE(outcome) << "the frame has not ended";
    return outcome.value_or(0xFFFFFFFF);
}

std::vector<std::uint32_t> Driver::frames(const std::vector<Bytes>& list) {
    std::vector<std::uint32_t> outcomes;
    outcomes.reserve(list.size());
    for (const Bytes& bytes : list) {
        outcomes.push_back(frame(bytes));
    }
    return outcomes;
}

std::uint32_t Driver::word(std::uint32_t offset) const {
    return bench_.machine().active_word(offset);
}

std::vector<std::uint32_t> Driver::bank() const {
    std::vector<std::uint32_t> words;
    for (const std::uint32_t offset :
         nic::checks::settings_offsets(bench_.suite().timeline().device.numbers())) {
        words.push_back(word(offset));
    }
    return words;
}

std::uint32_t Driver::generation() const {
    return bench_.value(spec::reg(REG_TBL_GEN)).value_or(0xFFFFFFFF);
}

void Driver::expect_words(std::initializer_list<Word> words, std::string_view when) const {
    for (const Word& expected : words) {
        EXPECT_EQ(word(expected.offset), expected.value)
            << "word at offset " << expected.offset << " " << when;
    }
}

void Driver::expect_rejected(const Bytes& bytes, std::string_view name) {
    const auto words = bank();
    const std::uint32_t before = generation();
    EXPECT_EQ(command(bytes), kErr) << name;
    EXPECT_EQ(bank(), words) << name;
    EXPECT_EQ(generation(), before) << name;
}

void Driver::expect_accepted(const Bytes& bytes, std::string_view name) {
    const std::uint32_t before = generation();
    EXPECT_EQ(command(bytes), kOk) << name;
    EXPECT_EQ(generation(), before + 1) << name;
}

void Driver::finish() {
    const auto& answers = bench_.answers();
    const bool any = !answers.empty();
    const bool changed =
        std::ranges::any_of(answers, [](std::uint32_t v) { return v >> 16U == 0; });
    // Harness and registers always judge, so naming one of them again asks for nothing.
    bench_.finish({CheckId::harness, CheckId::registers, CheckId::loop, CheckId::time,
                   CheckId::trace, CheckId::restart, any ? CheckId::acknowledge : CheckId::harness,
                   any ? CheckId::window : CheckId::harness,
                   changed ? CheckId::bank : CheckId::harness,
                   frames_ ? CheckId::classifier : CheckId::harness});
}

std::uint64_t commit_time(const Aim& aim) {
    Driver driver{aim.setup};
    driver.prepare(aim.before);
    EXPECT_EQ(driver.command(aim.command), kOk) << "the command whose COMMIT is the target";
    driver.finish();
    const auto& commits = driver.bench().commits();
    EXPECT_EQ(commits.size(), aim.before.size() + 1);
    return commits.empty() ? 0 : commits.back();
}

}  // namespace directed
