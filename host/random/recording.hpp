#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>

#include "interface/observation.hpp"

namespace nic::random {

/// The files of docs/automation.md that `nict trace` reads.
inline constexpr const char* kRegistersFile = "registers.jsonl";
inline constexpr const char* kRetainedFile = "firmware.bin";

/// Writes the record of one episode into a directory, in the place of an older one: one
/// line for each entry, and the retained RAM as far as the entries show it. A word that
/// nobody has read or written since the power-on is 0 there.
///
/// Every entry is in the files at once, so they are of use after a crash too.
class Recording final : public Observer {
  public:
    explicit Recording(const std::filesystem::path& directory);

    void observe(const Observation& entry) noexcept override;
    /// Throws if anything could not be written.
    void finish();

  private:
    std::ofstream registers_;
    std::fstream retained_;
};

}  // namespace nic::random
