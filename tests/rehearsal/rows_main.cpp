#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "card.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"
#include "machine.hpp"
#include "tests/directed/bench.hpp"

// The rows of tests/directed on the stand-ins. `--defect=F-01` plants a defect, and the
// last line of the output then names the first violation. `--seed=5` chooses among the
// freedoms, and `--freedom=` names one.
namespace {

/// The last arguments. The name must live as long as the stand-ins.
struct Chosen {
    std::string defect;
    std::string freedom;
    std::uint64_t seed = 0;
};

Chosen& chosen() {
    static Chosen arguments;
    return arguments;
}

rehearsal::Habits habits() {
    return {.defect = chosen().defect,
            .seed = chosen().seed,
            .part = directed::built_part(),
            .card_part = directed::built_card_part(),
            .freedom = chosen().freedom};
}

/// Keeps the first line that a check has written.
class FirstViolation final : public testing::EmptyTestEventListener {
  public:
    void OnTestPartResult(const testing::TestPartResult& result) override {
        const std::string_view message = result.message();
        if (const auto start = message.find("CHECK CHK-");
            first_.empty() && start != std::string_view::npos) {
            first_ = message.substr(start);
        }
    }
    void OnTestProgramEnd(const testing::UnitTest& /*program*/) override {
        std::cout << "FIRST " << (first_.empty() ? "no violation" : first_) << '\n';
    }

  private:
    std::string first_;
};

}  // namespace

std::unique_ptr<nic::Machine> nic::make_machine(Profile profile, const PowerOn& options,
                                                Observer& observer, Scheduler& scheduler) {
    return rehearsal::make_machine(profile, options, observer, scheduler, habits());
}

std::unique_ptr<nic::Device> nic::make_device(Profile profile, const PowerOn& options,
                                              Observer& observer) {
    return rehearsal::make_device(profile, options, observer, habits());
}

std::unique_ptr<nic::GuestClock> nic::make_guest_clock(Machine& machine, std::uint64_t now_ns) {
    return rehearsal::make_guest_clock(machine, now_ns, habits());
}

int main(int argc, char** argv) {
    testing::InitGoogleTest(&argc, argv);
    for (const std::string_view argument :
         std::span{argv, static_cast<std::size_t>(argc)}.subspan(1)) {
        if (argument.starts_with("--defect=")) {
            chosen().defect = argument.substr(argument.find('=') + 1);
        } else if (argument.starts_with("--freedom=")) {
            chosen().freedom = argument.substr(argument.find('=') + 1);
        } else if (argument.starts_with("--seed=")) {
            chosen().seed = std::stoull(std::string{argument.substr(argument.find('=') + 1)});
        } else {
            std::cerr << "unknown argument " << argument << '\n';
            return 2;
        }
    }
    // GoogleTest deletes it.
    testing::UnitTest::GetInstance()->listeners().Append(
        std::make_unique<FirstViolation>().release());
    return RUN_ALL_TESTS();
}
