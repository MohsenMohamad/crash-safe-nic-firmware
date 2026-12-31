#include "host/random/wire_tap.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <ios>
#include <iterator>
#include <span>
#include <stdexcept>
#include <vector>

#include "interface/observation.hpp"

namespace nic::random {

WireTap::WireTap(const std::filesystem::path& file, const MakeCapture& make)
    : file_{file, std::ios::binary | std::ios::trunc} {
    if (!file_) {
        throw std::runtime_error{file.string() + " cannot be written"};
    }
    file_ << std::unitbuf;
    capture_ = make(file_);
}

void WireTap::expect(std::span<const std::uint8_t> bytes) {
    std::vector<std::byte>& frame = on_the_way_[next_++];
    std::ranges::transform(bytes, std::back_inserter(frame),
                           [](std::uint8_t byte) { return std::byte{byte}; });
}

void WireTap::observe(const Observation& entry) {
    if (entry.kind != Observed::classify_begin) {
        return;
    }
    const auto frame = on_the_way_.find(entry.address);
    if (frame != on_the_way_.end()) {
        capture_->received(entry.time_ns, frame->second);
        on_the_way_.erase(frame);
    }
}

void WireTap::finish() {
    file_.flush();
    if (!file_) {
        throw std::runtime_error{"the packet capture could not be written"};
    }
}

}  // namespace nic::random
