#include "host/explore/tests/stand_in.hpp"

#include <functional>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "host/explore/subject.hpp"
#include "host/random/operation.hpp"
#include "host/random/tests/stand_in.hpp"
#include "host/random/tests/stand_in_memory.hpp"
#include "interface/firmware_port.h"
#include "interface/testbench.hpp"

namespace nic::explore {
namespace {

class StandInSubject final : public Subject {
  public:
    StandInSubject(Profile profile, const PowerOn& options, Observer& observer,
                   Scheduler& scheduler, random::Flaw flaw, std::vector<firmware_word> words)
        : machine_{random::make_stand_in(profile, options, observer, scheduler, flaw,
                                         random::Scope::coalescing)},
          words_{std::move(words)} {}

    [[nodiscard]] Machine& machine() override { return *machine_; }
    [[nodiscard]] firmware_memory state() override {
        return {.data = &machine_->memory(), .size = sizeof(random::FirmwareMemory)};
    }
    [[nodiscard]] std::span<const firmware_word> words() const override { return words_; }

  private:
    std::unique_ptr<random::StandInMachine> machine_;
    std::vector<firmware_word> words_;
};

}  // namespace

MakeSubject stand_in(random::Flaw flaw,
                     const std::function<void(std::vector<firmware_word>&)>& edit) {
    std::vector<firmware_word> words = random::varying_words();
    if (edit) {
        edit(words);
    }
    return [flaw, words](Profile profile, const PowerOn& options, Observer& observer,
                         Scheduler& scheduler) {
        return std::make_unique<StandInSubject>(profile, options, observer, scheduler, flaw, words);
    };
}

}  // namespace nic::explore
