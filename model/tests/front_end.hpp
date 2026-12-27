#pragma once

#include <gtest/gtest.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "adapter/unique_fd.hpp"
#include "adapter/vhost_message.hpp"

namespace nic {

using Bytes = std::vector<std::uint8_t>;

/// Writes one message as the protocol describes it, with its descriptors.
class FrontEnd {
  public:
    static constexpr std::uint32_t VERSION = 1;
    static constexpr std::uint32_t NEEDS_REPLY = 8;

    FrontEnd() {
        std::array<int, 2> ends{};
        EXPECT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, ends.data()), 0);
        own_ = UniqueFd{ends[0]};
        other_ = UniqueFd{ends[1]};
    }

    [[nodiscard]] UniqueFd take_other_end() { return std::move(other_); }
    void close() { own_ = UniqueFd{}; }

    template <typename... Numbers>
    [[nodiscard]] static Bytes payload(Numbers... numbers) {
        Bytes bytes;
        (append(bytes, numbers), ...);
        return bytes;
    }
    [[nodiscard]] static Bytes message(Request request, const Bytes& payload,
                                       std::uint32_t flags = VERSION) {
        Bytes bytes = FrontEnd::payload(std::to_underlying(request), flags,
                                        static_cast<std::uint32_t>(payload.size()));
        bytes.insert(bytes.end(), payload.begin(), payload.end());
        return bytes;
    }
    void send_bytes(std::span<const std::uint8_t> bytes, std::span<const int> files = {}) const {
        Bytes copy{bytes.begin(), bytes.end()};
        iovec place{.iov_base = copy.data(), .iov_len = copy.size()};
        alignas(cmsghdr) std::array<std::byte, CMSG_SPACE(sizeof(int) * 16)> ancillary{};
        msghdr header{};
        header.msg_iov = &place;
        header.msg_iovlen = 1;
        if (!files.empty()) {
            header.msg_control = ancillary.data();
            header.msg_controllen = CMSG_SPACE(files.size_bytes());
            cmsghdr* const part = CMSG_FIRSTHDR(&header);
            part->cmsg_level = SOL_SOCKET;
            part->cmsg_type = SCM_RIGHTS;
            part->cmsg_len = CMSG_LEN(files.size_bytes());
            std::memcpy(CMSG_DATA(part), files.data(), files.size_bytes());
        }
        EXPECT_EQ(::sendmsg(own_.get(), &header, MSG_NOSIGNAL), std::ssize(copy));
    }
    void send(Request request, const Bytes& payload = {}, std::span<const int> files = {}) const {
        send_bytes(message(request, payload), files);
    }

    /// The payload of the next reply, nothing if there is none.
    [[nodiscard]] std::optional<Bytes> reply(Request request) const {
        std::array<std::uint32_t, 3> header{};
        if (::recv(own_.get(), header.data(), sizeof(header), 0) != sizeof(header)) {
            return std::nullopt;
        }
        EXPECT_EQ(header[0], std::to_underlying(request));
        EXPECT_EQ(header[1], VERSION | 4U);
        Bytes bytes(header[2]);
        EXPECT_EQ(::recv(own_.get(), bytes.data(), bytes.size(), 0), std::ssize(bytes));
        return bytes;
    }

  private:
    template <typename Number>
    static void append(Bytes& bytes, Number number) {
        const auto raw = std::as_bytes(std::span{&number, 1});
        std::ranges::transform(raw, std::back_inserter(bytes),
                               [](std::byte byte) { return std::to_integer<std::uint8_t>(byte); });
    }

    UniqueFd own_;
    UniqueFd other_;
};

/// Guest memory in a file, as QEMU shares it.
class SharedMemory {
  public:
    explicit SharedMemory(std::size_t size) : file_{::memfd_create("guest", 0)} {
        EXPECT_EQ(::ftruncate(file_.get(), static_cast<off_t>(size)), 0);
        void* const start =
            ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, file_.get(), 0);
        bytes_ = {static_cast<std::byte*>(start), size};
    }
    SharedMemory(const SharedMemory&) = delete;
    SharedMemory& operator=(const SharedMemory&) = delete;
    SharedMemory(SharedMemory&&) = delete;
    SharedMemory& operator=(SharedMemory&&) = delete;
    ~SharedMemory() { ::munmap(bytes_.data(), bytes_.size()); }

    [[nodiscard]] int file() const { return file_.get(); }
    [[nodiscard]] std::span<std::byte> bytes() const { return bytes_; }

  private:
    UniqueFd file_;
    std::span<std::byte> bytes_;
};

/// An event counter: kick or call.
class Signal {
  public:
    [[nodiscard]] int file() const { return file_.get(); }
    void raise() const {
        const std::uint64_t one = 1;
        EXPECT_EQ(::write(file_.get(), &one, sizeof(one)), std::ssize(std::array<char, 8>{}));
    }
    /// How often it was raised since the last call.
    [[nodiscard]] std::uint64_t take() const {
        std::uint64_t count = 0;
        return ::read(file_.get(), &count, sizeof(count)) < 0 ? 0 : count;
    }

  private:
    UniqueFd file_{::eventfd(0, EFD_NONBLOCK)};
};

}  // namespace nic
