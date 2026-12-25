#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace nic {

/// What a frame from the guest asks of the peer 10.0.0.2.
struct PeerAnswer {
    /// Set for an ICMP echo request.
    struct Echo {
        std::uint16_t identifier = 0;
        std::uint16_t sequence = 0;
    };
    std::optional<Echo> echo;
    std::vector<std::uint8_t> frame;
};

/// The other end of the wire in stage 0: a host that answers ARP requests and
/// pings for its address, and nothing else.
[[nodiscard]] std::optional<PeerAnswer> answer_as_peer(std::span<const std::uint8_t> frame);

}  // namespace nic
