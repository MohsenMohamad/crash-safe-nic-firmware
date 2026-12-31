#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <ostream>
#include <span>
#include <vector>

#include "interface/observation.hpp"
#include "interface/testbench.hpp"

namespace nic::random {

/// `nic::make_capture`, or one of the tests.
using MakeCapture = std::function<std::unique_ptr<Capture>(std::ostream& file)>;

/// Writes the frames at the cable of one episode to a file (docs/automation.md, *Packet
/// capture*), in the place of an older one. A frame is in the file as soon as it happens, so
/// the file is of use after a crash too.
class WireTap {
  public:
    WireTap(const std::filesystem::path& file, const MakeCapture& make);

    /// For the card, which tells it every frame that it has sent.
    [[nodiscard]] Wire* wire() { return capture_.get(); }
    /// Before each frame that the card gets. It can arrive much later.
    void expect(std::span<const std::uint8_t> bytes);
    /// Every entry of the record: a frame that arrives has one.
    void observe(const Observation& entry);
    /// Throws if anything could not be written.
    void finish();

  private:
    std::ofstream file_;
    std::unique_ptr<Capture> capture_;
    std::uint32_t next_ = 0;  ///< The number of the next frame.
    std::map<std::uint32_t, std::vector<std::byte>> on_the_way_;
};

}  // namespace nic::random
