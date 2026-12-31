#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <ostream>
#include <span>

#include "interface/testbench.hpp"

namespace nic::random {

/// One line for each frame: the kind of its entry in the record, the time and the length.
class TextCapture final : public Capture {
  public:
    explicit TextCapture(std::ostream& file) : file_{&file} {}

    void received(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept override {
        *file_ << "classify_begin " << time_ns << " " << frame.size() << "\n";
    }
    void sent(std::uint64_t time_ns, std::span<const std::byte> frame) noexcept override {
        *file_ << "frame_sent " << time_ns << " " << frame.size() << "\n";
    }

  private:
    std::ostream* file_;
};

inline std::unique_ptr<Capture> make_text_capture(std::ostream& file) {
    return std::make_unique<TextCapture>(file);
}

}  // namespace nic::random
