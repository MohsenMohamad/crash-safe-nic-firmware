#pragma once

#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <vector>

#include "bench.hpp"
#include "interface/testbench.hpp"
#include "stimuli.hpp"
#include "traffic.hpp"

/// What the rows of docs/verification/stage-2.md have in common.
namespace directed {

inline constexpr std::uint32_t kOk = 0;
inline constexpr std::uint32_t kErr = 1;

// The drops of `classify_end`.
inline constexpr std::uint32_t kLength = 0x102;
inline constexpr std::uint32_t kLink = 0x103;
inline constexpr std::uint32_t kMode = 0x104;
inline constexpr std::uint32_t kVlan = 0x105;

inline constexpr std::uint64_t kMicrosecond = 1'000;
inline constexpr std::uint64_t kMillisecond = 1'000'000;

[[nodiscard]] constexpr std::uint64_t without_feature(std::uint32_t bit) {
    return kAllFeatures & ~(std::uint64_t{1} << bit);
}

/// Offset and value of a word of the settings bank.
struct Word {
    constexpr Word(std::uint32_t where, std::uint32_t content) : offset{where}, value{content} {}

    std::uint32_t offset;
    std::uint32_t value;
};

/// The card in the clear state with DRIVER_OK, at S + 1 ms, and the driver of the
/// host.
class Driver {
  public:
    struct Setup {
        /// Nothing leaves DRIVER_OK clear.
        std::optional<std::uint64_t> features = kAllFeatures;
        nic::PowerOn options;
        nic::Profile profile = nic::Profile::primary;
    };
    explicit Driver(const Setup& setup);
    Driver() : Driver(Setup{}) {}

    [[nodiscard]] Bench& bench() { return bench_; }
    [[nodiscard]] const Bench& bench() const { return bench_; }
    [[nodiscard]] nic::checks::JudgedMachine& card() { return bench_.machine(); }

    /// Posts the command and waits for its status, 40 ms at most.
    std::uint32_t command(const Bytes& bytes);
    /// The same for each of them.
    std::vector<std::uint32_t> commands(const std::vector<Bytes>& list);
    /// Every command is OK. For the setup of a row.
    void prepare(const std::vector<Bytes>& list);
    /// A frame that arrives now and ends at once: its pair or its drop.
    std::uint32_t frame(const Bytes& bytes);
    std::vector<std::uint32_t> frames(const std::vector<Bytes>& list);
    void run_for(std::uint64_t time_ns) { card().run_until(card().now_ns() + time_ns); }

    [[nodiscard]] std::uint32_t word(std::uint32_t offset) const;
    /// Every word that the profile lists, the lowest offset first.
    [[nodiscard]] std::vector<std::uint32_t> bank() const;
    [[nodiscard]] std::uint32_t generation() const;
    void expect_words(std::initializer_list<Word> words, std::string_view when = "") const;

    /// The command gets ERR, and the bank and TBL_GEN stay as they are.
    void expect_rejected(const Bytes& bytes, std::string_view name);
    /// The command gets OK in one COMMIT.
    void expect_accepted(const Bytes& bytes, std::string_view name);

    /// Closes the record. The checks for commands and frames must have had some, if the
    /// row has any.
    void finish();

  private:
    Bench bench_;
    bool frames_ = false;
};

/// A command whose COMMIT a row aims at.
struct Aim {
    Driver::Setup setup;
    std::vector<Bytes> before;
    Bytes command;
};
/// The time of its COMMIT, from a run without frames. The record of a run with a frame
/// is the same up to its arrival (BEH-02).
[[nodiscard]] std::uint64_t commit_time(const Aim& aim);

}  // namespace directed
