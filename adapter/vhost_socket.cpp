#include "adapter/vhost_socket.hpp"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/uio.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <iterator>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "adapter/unique_fd.hpp"
#include "adapter/vhost_message.hpp"

namespace nic {
namespace {

/// Takes the file descriptors out of the ancillary data. False if some were lost.
bool take_files(msghdr& header, std::vector<UniqueFd>& files) {
    for (cmsghdr* part = CMSG_FIRSTHDR(&header); part != nullptr;
         part = CMSG_NXTHDR(&header, part)) {
        if (part->cmsg_level != SOL_SOCKET || part->cmsg_type != SCM_RIGHTS) {
            continue;
        }
        std::vector<int> descriptors((part->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        std::memcpy(descriptors.data(), CMSG_DATA(part), descriptors.size() * sizeof(int));
        for (const int descriptor : descriptors) {
            files.emplace_back(descriptor);
        }
    }
    return (header.msg_flags & MSG_CTRUNC) == 0;
}

/// The size of a message as far as it is known: the header, and then all of it.
std::expected<std::size_t, ProtocolError> wanted_size(std::span<const std::uint8_t> received) {
    if (received.size() < kHeaderSize) {
        return kHeaderSize;
    }
    return payload_size(received.first<kHeaderSize>()).transform([](std::size_t payload) {
        return kHeaderSize + payload;
    });
}

}  // namespace

void set_nonblocking(const UniqueFd& descriptor) {
    ::fcntl(descriptor.get(), F_SETFL, ::fcntl(descriptor.get(), F_GETFL) | O_NONBLOCK);
}

VhostSocket::VhostSocket(UniqueFd socket) : socket_{std::move(socket)} { set_nonblocking(socket_); }

std::expected<std::optional<VhostSocket::Incoming>, ProtocolError> VhostSocket::receive() {
    while (true) {
        const auto wanted = wanted_size(received_);
        if (!wanted) {
            return std::unexpected(wanted.error());
        }
        if (received_.size() == *wanted) {
            break;
        }
        // Never more than one message, so that descriptors stay with their message.
        const auto more = read(*wanted - received_.size());
        if (!more) {
            return std::unexpected(more.error());
        }
        if (!*more) {
            return std::nullopt;
        }
    }
    auto message = parse_message(std::exchange(received_, {}), files_.size());
    if (!message) {
        return std::unexpected(message.error());
    }
    return Incoming{.message = std::move(*message), .files = std::exchange(files_, {})};
}

/// At most `size` bytes. False if there is nothing to read.
std::expected<bool, ProtocolError> VhostSocket::read(std::size_t size) {
    std::array<std::uint8_t, kHeaderSize + kMaxPayload> bytes{};
    iovec place{.iov_base = bytes.data(), .iov_len = size};
    alignas(cmsghdr) std::array<std::byte, CMSG_SPACE(sizeof(int) * kMaxRegions)> ancillary{};
    msghdr header{};
    header.msg_iov = &place;
    header.msg_iovlen = 1;
    header.msg_control = ancillary.data();
    header.msg_controllen = ancillary.size();
    const ssize_t received = ::recvmsg(socket_.get(), &header, MSG_CMSG_CLOEXEC);
    if (received < 0) {
        return errno == EAGAIN ? std::expected<bool, ProtocolError>{false}
                               : std::unexpected("the connection failed");
    }
    if (!take_files(header, files_)) {
        return std::unexpected("too many file descriptors");
    }
    if (received == 0) {
        return std::unexpected(received_.empty() ? "closed" : "closed inside a message");
    }
    received_.append_range(std::span{bytes}.first(static_cast<std::size_t>(received)));
    return true;
}

std::expected<void, ProtocolError> VhostSocket::send(std::span<const std::uint8_t> reply) const {
    const ssize_t size = ::send(socket_.get(), reply.data(), reply.size(), MSG_NOSIGNAL);
    if (size != std::ssize(reply)) {
        return std::unexpected("the front-end does not take a reply");
    }
    return {};
}

}  // namespace nic
