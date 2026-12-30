#include "host/random/recording.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "interface/observation.hpp"

namespace nic::random {
namespace {

std::string read(const std::filesystem::path& path) {
    std::ifstream stream{path, std::ios::binary};
    return {std::istreambuf_iterator<char>{stream}, {}};
}

class RecordingTest : public testing::Test {
  protected:
    void SetUp() override {
        const auto* const test = testing::UnitTest::GetInstance()->current_test_info();
        directory_ = std::filesystem::path{testing::TempDir()} /
                     std::format("recording-{}-{}", test->name(), ::getpid());
        std::filesystem::remove_all(directory_);
    }
    void TearDown() override { std::filesystem::remove_all(directory_); }

    [[nodiscard]] const std::filesystem::path& directory() const { return directory_; }

  private:
    std::filesystem::path directory_;
};

Observation entry(std::uint64_t number, Observed kind, std::uint32_t address = 0,
                  std::uint32_t value = 0, std::uint64_t guest = 0) {
    return {.number = number,
            .time_ns = number * 100,
            .address = address,
            .value = value,
            .kind = kind,
            .guest = guest};
}

/// The name of a kind in its declaration, or nothing for a number that is no kind. GCC and
/// Clang write a kind as `nic::Observed::read` into the name of this function, and any other
/// number as `(nic::Observed)200`.
template <Observed kKind>
constexpr std::string_view declared_name() {
    constexpr std::string_view kBefore = "kKind = nic::Observed::";
    std::string_view text = std::source_location::current().function_name();
    const std::size_t place = text.find(kBefore);
    if (place == std::string_view::npos) {
        return {};
    }
    text.remove_prefix(place + kBefore.size());
    return text.substr(0, text.find_first_of(";]"));
}
static_assert(declared_name<Observed::cpu_start>() == "cpu_start");
static_assert(declared_name<Observed{255}>().empty());

/// One for each number that fits the type, so a new kind is here without a change.
constexpr auto kDeclaredNames = []<std::size_t... kNumbers>(std::index_sequence<kNumbers...>) {
    return std::array{declared_name<Observed{kNumbers}>()...};
}(std::make_index_sequence<256>{});

/// The example record of docs/spec/firmware.md is the first one of the trace.
TEST_F(RecordingTest, WritesEachEntryAndTheRetainedRamAtOnce) {
    Recording recording{directory()};
    recording.observe(entry(0, Observed::cpu_start));
    recording.observe(entry(1, Observed::read, 0x40030FF8, 0x54524143));
    recording.observe(entry(2, Observed::write, 0x40031000, 0x000061A8));
    recording.observe(entry(3, Observed::write, 0x40031004, 0x00010103));
    // Neither of these is a word of the retained RAM.
    recording.observe(entry(4, Observed::write, 0x40031009, 0xFFFFFFFF));
    recording.observe(entry(5, Observed::write, 0x40032000, 0xFFFFFFFF));
    recording.observe(entry(6, Observed::guest_write, 0x40030000, 0xFFFFFFFF, ~std::uint64_t{0}));

    EXPECT_EQ(read(directory() / kRegistersFile),
              R"({"number":0,"time_ns":0,"kind":"cpu_start","address":0,"value":0,"guest":0}
{"number":1,"time_ns":100,"kind":"read","address":1073942520,"value":1414676803,"guest":0}
{"number":2,"time_ns":200,"kind":"write","address":1073942528,"value":25000,"guest":0}
{"number":3,"time_ns":300,"kind":"write","address":1073942532,"value":65795,"guest":0}
{"number":4,"time_ns":400,"kind":"write","address":1073942537,"value":4294967295,"guest":0}
{"number":5,"time_ns":500,"kind":"write","address":1073946624,"value":4294967295,"guest":0}
{"number":6,"time_ns":600,"kind":"guest_write","address":1073938432,"value":4294967295,"guest":18446744073709551615}
)");
    using std::string_view_literals::operator""sv;
    std::string retained(0x2000, '\0');
    retained.replace(0x0FF8, 4, "CART");
    retained.replace(0x1000, 8, "\xa8\x61\x00\x00\x03\x01\x01\x00"sv);
    EXPECT_EQ(read(directory() / kRetainedFile), retained);
    EXPECT_NO_THROW(recording.finish());
}

/// `nict trace` refuses a file with a kind that it does not know.
TEST_F(RecordingTest, NamesEveryKind) {
    Recording recording{directory()};
    std::string expected;
    std::uint64_t number = 0;
    for (std::size_t kind = 0; kind < kDeclaredNames.size(); ++kind) {
        if (kDeclaredNames.at(kind).empty()) {
            continue;
        }
        recording.observe(entry(number, static_cast<Observed>(kind)));
        expected += std::format(
            "{{\"number\":{},\"time_ns\":{},\"kind\":\"{}\",\"address\":0,\"value\":0,\"guest\":0}}"
            "\n",
            number, number * 100, kDeclaredNames.at(kind));
        ++number;
    }
    EXPECT_EQ(read(directory() / kRegistersFile), expected);
}

TEST_F(RecordingTest, TakesThePlaceOfAnOlderOne) {
    Recording{directory()}.observe(entry(0, Observed::write, 0x40030000, 1));
    Recording{directory()}.observe(entry(0, Observed::closed));
    EXPECT_EQ(
        read(directory() / kRegistersFile),
        "{\"number\":0,\"time_ns\":0,\"kind\":\"closed\",\"address\":0,\"value\":0,\"guest\":0}\n");
    EXPECT_EQ(read(directory() / kRetainedFile), std::string(0x2000, '\0'));
}

TEST_F(RecordingTest, ThrowsIfItCannotWrite) {
    std::filesystem::create_directories(directory());
    std::filesystem::create_symlink("/dev/full", directory() / kRegistersFile);
    Recording recording{directory()};
    recording.observe(entry(0, Observed::closed));
    EXPECT_THROW(recording.finish(), std::runtime_error);
    EXPECT_THROW(Recording{directory() / kRetainedFile}, std::exception);
}

}  // namespace
}  // namespace nic::random
