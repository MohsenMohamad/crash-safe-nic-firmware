#include "play.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "card.hpp"
#include "host/checks/check.hpp"
#include "host/checks/judged.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"
#include "machine.hpp"

namespace rehearsal {

std::string lines_of(const std::vector<nic::checks::Violation>& violations) {
    std::string lines;
    for (const auto& violation : violations) {
        lines += to_string(violation) + "\n";
    }
    return lines;
}

Play::Play(const Habits& habits, const nic::PowerOn& options, nic::Profile profile,
           std::uint64_t features)
    : card_{std::make_unique<nic::checks::JudgedMachine>(
          profile, options, nic::checks::Judgement{.stage = 2, .left_out = {}},
          [habits](nic::Profile of, const nic::PowerOn& with, nic::Observer& observer,
                   nic::Scheduler& scheduler) {
              return make_machine(of, with, observer, scheduler, habits);
          },
          this)} {
    card_->set_driver_ok(features);
    run_for(1'000'000);
}

void Play::command(const std::vector<std::uint8_t>& bytes) {
    constexpr int kSteps = 400;
    card_->post_command(bytes);
    for (int step = 0; step < kSteps && card_->suite().timeline().host.command(); ++step) {
        run_for(100'000);
    }
}

void Play::frame(const std::vector<std::uint8_t>& bytes) {
    card_->receive(bytes, card_->now_ns(), 0);
    run_for(1'000);
}

void Play::run_for(std::uint64_t time_ns) { card_->run_until(card_->now_ns() + time_ns); }

std::vector<nic::checks::Violation> Play::finish() {
    run_for(1'000'000);
    return card_->finish();
}

}  // namespace rehearsal
