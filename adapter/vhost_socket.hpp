#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <vector>

#include "adapter/unique_fd.hpp"
#include "adapter/vhost_message.hpp"

namespace nic {

/// The socket of one vhost-user connection. It gives whole messages with their descriptors.
class VhostSocket {
  public:
    struct Incoming {
        Message message;
        std::vector<UniqueFd> files;
    };

    explicit VhostSocket(UniqueFd socket);

    [[nodiscard]] int get() const { return socket_.get(); }

    /// The next message, nothing if it is not complete yet. An error means that the connection
    /// is over.
    [[nodiscard]] std::expected<std::optional<Incoming>, ProtocolError> receive();
    [[nodiscard]] std::expected<void, ProtocolError> send(
        std::span<const std::uint8_t> reply) const;

  private:
    [[nodiscard]] std::expected<bool, ProtocolError> read(std::size_t size);

    UniqueFd socket_;
    std::vector<std::uint8_t> received_;
    std::vector<UniqueFd> files_;
};

/// A front-end that gives a descriptor cannot block the device with it.
void set_nonblocking(const UniqueFd& descriptor);

}  // namespace nic
