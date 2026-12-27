#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "adapter/peer.hpp"
#include "adapter/split_ring.hpp"
#include "interface/observation.hpp"

namespace nic {

/// Receives one JSON object for each line.
using LineSink = std::function<void(std::string_view)>;

/// The record of the device process, by docs/automation.md. It is written from the entries of
/// the machine and from what the connection does.
///
/// Lines wait until flush(), because an entry comes in the middle of an access of the firmware,
/// where nothing may throw.
class ProcessRecord {
  public:
    explicit ProcessRecord(std::uint32_t queues) : counts_(queues) {}

    /// A line without fields, or with fields that are ready: `"name":value`.
    void add(std::string_view event, std::string_view fields = {});
    void flush(const LineSink& sink);
    /// The last lines: what became of the chains of each queue.
    void add_queues();

    /// Every entry of the machine comes here. `chain` is what a fetch has fetched.
    void observe(const Observation& entry);
    void fetched(const Observation& entry, const std::optional<Chain>& chain);

    /// Gives the line of an echo request, once the fate of the answer is known.
    void answer_sent(std::uint32_t frame, const PeerAnswer::Echo& echo);

  private:
    struct Counts {
        std::uint64_t fetched = 0;
        std::uint64_t returned = 0;
        std::uint64_t discarded = 0;
    };
    /// The last frame that was fetched to be sent.
    struct Frame {
        std::uint64_t chain = 0;
        std::uint64_t bytes = 0;  ///< With its header.
    };
    struct Command {
        std::optional<Chain> chain;
        std::string fields;  ///< Of its line, without the status.
    };

    void read_command();
    void end_frame(const Observation& entry);

    std::vector<std::string> lines_;
    std::vector<Counts> counts_;
    Frame frame_;
    Command command_;
    std::map<std::uint32_t, PeerAnswer::Echo> echoes_;
};

}  // namespace nic
