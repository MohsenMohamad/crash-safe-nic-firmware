#include "host/random/recording.hpp"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>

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
                  std::uint32_t value = 0) {
    return {.number = number,
            .time_ns = number * 100,
            .address = address,
            .value = value,
            .kind = kind};
}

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
    recording.observe(entry(6, Observed::level, 0x40030000, 0xFFFFFFFF));

    EXPECT_EQ(read(directory() / kRegistersFile),
              R"({"number":0,"time_ns":0,"kind":"cpu_start","address":0,"value":0}
{"number":1,"time_ns":100,"kind":"read","address":1073942520,"value":1414676803}
{"number":2,"time_ns":200,"kind":"write","address":1073942528,"value":25000}
{"number":3,"time_ns":300,"kind":"write","address":1073942532,"value":65795}
{"number":4,"time_ns":400,"kind":"write","address":1073942537,"value":4294967295}
{"number":5,"time_ns":500,"kind":"write","address":1073946624,"value":4294967295}
{"number":6,"time_ns":600,"kind":"level","address":1073938432,"value":4294967295}
)");
    using std::string_view_literals::operator""sv;
    std::string retained(0x2000, '\0');
    retained.replace(0x0FF8, 4, "CART");
    retained.replace(0x1000, 8, "\xa8\x61\x00\x00\x03\x01\x01\x00"sv);
    EXPECT_EQ(read(directory() / kRetainedFile), retained);
    EXPECT_NO_THROW(recording.finish());
}

TEST_F(RecordingTest, TakesThePlaceOfAnOlderOne) {
    Recording{directory()}.observe(entry(0, Observed::write, 0x40030000, 1));
    Recording{directory()}.observe(entry(0, Observed::closed));
    EXPECT_EQ(read(directory() / kRegistersFile),
              "{\"number\":0,\"time_ns\":0,\"kind\":\"closed\",\"address\":0,\"value\":0}\n");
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
