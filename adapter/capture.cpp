// The packet capture of docs/automation.md.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <ostream>
#include <span>
#include <string>

#include "interface/testbench.hpp"

namespace nic {
namespace {

constexpr std::uint32_t kNanoseconds = 0xA1B23C4D;  // The magic for times in ns.
constexpr std::uint32_t kVersion = 2 | (4U << 16U);
constexpr std::uint32_t kLongestFrame = 65'535;
constexpr std::uint32_t kEthernet = 1;
constexpr std::uint64_t kNsPerS = 1'000'000'000;

/// Little-endian on every machine.
void append(std::string& bytes, std::uint32_t word) {
    for (const std::uint32_t shift : {0U, 8U, 16U, 24U}) {
        bytes.push_back(static_cast<char>(word >> shift));
    }
}

class PcapFile final : public Capture {
  public:
    explicit PcapFile(std::ostream& file) : file_{&file} {
        std::string header;
        for (const std::uint32_t word :
             std::array{kNanoseconds, kVersion, 0U, 0U, kLongestFrame, kEthernet}) {
            append(header, word);
        }
        *file_ << header;
    }

    void received(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept override {
        add(time_ns, frame);
    }
    void sent(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept override {
        add(time_ns, frame);
    }

  private:
    void add(std::uint64_t time_ns, std::span<const std::byte> frame) {
        const auto length = static_cast<std::uint32_t>(frame.size());
        std::string record;
        append(record, static_cast<std::uint32_t>(time_ns / kNsPerS));
        append(record, static_cast<std::uint32_t>(time_ns % kNsPerS));
        append(record, length);
        append(record, length);
        for (const std::byte byte : frame) {
            record.push_back(static_cast<char>(byte));
        }
        *file_ << record;
    }

    std::ostream* file_;
};

}  // namespace

std::unique_ptr<Capture> make_capture(std::ostream& file) {
    return std::make_unique<PcapFile>(file);
}

}  // namespace nic
