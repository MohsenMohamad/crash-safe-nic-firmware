#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "host/random/recording.hpp"
#include "interface/observation.hpp"
#include "interface/testbench.hpp"
#include "tests/rv32/recordings.hpp"

/// Runs all recordings or the named ones on the native build, and saves each run in
/// DIRECTORY/NAME (host/random/README.md, Saved run). Prints the name of each, and behind a
/// tab what a check found in it.
///
///   rv32_recorder DIRECTORY [NAME...]
///
/// Exit codes: 0 all recorded, 1 a check failed on the native build, 2 anything else.
namespace {

/// Gives every entry to the file and to whoever else observes the run.
class Tee final : public nic::Observer {
  public:
    explicit Tee(const std::filesystem::path& directory) : file_{directory} {}

    void forward_to(nic::Observer& next) { next_ = &next; }
    void observe(const nic::Observation& entry) noexcept override {
        file_.observe(entry);
        if (next_ != nullptr) {
            next_->observe(entry);
        }
    }
    void finish() { file_.finish(); }

  private:
    nic::random::Recording file_;
    nic::Observer* next_ = nullptr;
};

/// Returns what a check found, or nothing.
std::string record(const rv32::Recording& recording, const std::filesystem::path& directory) {
    Tee tee{directory / recording.name};
    std::string violation = recording.run([&](nic::Profile profile, const nic::PowerOn& options,
                                              nic::Observer& observer, nic::Scheduler& scheduler) {
        tee.forward_to(observer);
        return nic::make_machine(profile, options, tee, scheduler);
    });
    tee.finish();
    return violation;
}

int record_all(const std::filesystem::path& directory, const std::vector<std::string>& names) {
    std::vector<rv32::Recording> chosen = rv32::recordings(BUILT_PART, BUILT_CARD_PART);
    for (const std::string& name : names) {
        if (!std::ranges::contains(chosen, name, &rv32::Recording::name)) {
            std::cerr << "there is no recording " << name << '\n';
            return 2;
        }
    }
    if (!names.empty()) {
        std::erase_if(chosen, [&](const rv32::Recording& recording) {
            return !std::ranges::contains(names, recording.name);
        });
    }
    int code = 0;
    for (const rv32::Recording& recording : chosen) {
        std::cout << recording.name;
        if (const std::string violation = record(recording, directory); !violation.empty()) {
            std::cout << '\t' << violation;
            code = 1;
        }
        std::cout << '\n';
    }
    return code;
}

}  // namespace

int main(int argc, char** argv) {
    const std::span words{argv, static_cast<std::size_t>(argc)};
    if (words.size() < 2) {
        std::cerr << "usage: rv32_recorder DIRECTORY [NAME...]\n";
        return 2;
    }
    try {
        return record_all(words[1], {words.begin() + 2, words.end()});
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
}
