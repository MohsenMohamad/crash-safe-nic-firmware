#include "adapter/fixed_device.hpp"

#include <gtest/gtest.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "guest_driver.h"
#include "support.hpp"

namespace {

using support::Bytes;
using support::from_hex;
using support::join;
using support::little_endian;

// Numbers of the vhost-user protocol document of QEMU 10.2.1.
enum Request : std::uint8_t {
    kGetFeatures = 1,
    kSetFeatures = 2,
    kSetOwner = 3,
    kSetMemTable = 5,
    kSetVringNum = 8,
    kSetVringAddr = 9,
    kSetVringBase = 10,
    kGetVringBase = 11,
    kSetVringKick = 12,
    kSetVringCall = 13,
    kGetProtocolFeatures = 15,
    kSetProtocolFeatures = 16,
    kGetQueueNum = 17,
    kSetVringEnable = 18,
    kSetBackendReqFd = 21,
    kGetConfig = 24,
};
constexpr std::uint32_t kNeedReply = 0x8;
constexpr std::uint64_t kProtocolFeaturesBit = 0x40000000;

constexpr std::uint16_t kRingSize = 8;
constexpr std::uint32_t kQueues = 9;
constexpr std::uint32_t kControl = 8;
constexpr std::uint64_t kUserBase = 0x7f0000000000;
constexpr std::uint64_t kQueueSpace = 0x2000;
constexpr std::uint64_t kBufferOffset = 0x1000;

Bytes u32(std::uint32_t first, std::uint32_t second) { return little_endian(first, second); }

/// A device with its front-end and its driver at the other end. The guest address
/// of a byte is its offset in the shared memory.
class FixedDeviceTest : public testing::Test {
  protected:
    FixedDeviceTest() { connect(); }

    void connect() {
        std::array<int, 2> ends{};
        EXPECT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends.data()), 0);
        front_end_ = nic::UniqueFd{ends[0]};
        device_socket_ = ends[1];
        device_.emplace(nic::UniqueFd{ends[1]},
                        [this](std::string_view line) { records_.emplace_back(line); });
    }

    /// Lets the device handle everything that waits. False if it gave up.
    bool settle() {
        while (true) {
            std::vector<pollfd> waiting;
            for (const int descriptor : device_->descriptors()) {
                waiting.push_back({.fd = descriptor, .events = POLLIN, .revents = 0});
            }
            if (::poll(waiting.data(), waiting.size(), 0) <= 0) {
                return true;
            }
            const auto ready =
                std::ranges::find_if(waiting, [](const pollfd& one) { return one.revents != 0; });
            if (!device_->on_readable(ready->fd)) {
                return false;
            }
        }
    }

    void write_raw(const Bytes& bytes, std::initializer_list<int> files = {}) const {
        iovec place{.iov_base = const_cast<std::uint8_t*>(bytes.data()),  // NOLINT
                    .iov_len = bytes.size()};
        alignas(cmsghdr) std::array<std::byte, CMSG_SPACE(sizeof(int) * 16)> ancillary{};
        msghdr header{};
        header.msg_iov = &place;
        header.msg_iovlen = 1;
        if (files.size() != 0) {
            header.msg_control = ancillary.data();
            header.msg_controllen = CMSG_SPACE(sizeof(int) * files.size());
            cmsghdr* part = CMSG_FIRSTHDR(&header);
            part->cmsg_level = SOL_SOCKET;
            part->cmsg_type = SCM_RIGHTS;
            part->cmsg_len = CMSG_LEN(sizeof(int) * files.size());
            std::memcpy(CMSG_DATA(part), std::data(files), sizeof(int) * files.size());
        }
        EXPECT_EQ(::sendmsg(front_end_.get(), &header, MSG_NOSIGNAL), std::ssize(bytes));
    }

    bool request(std::uint32_t number, const Bytes& payload, std::initializer_list<int> files = {},
                 std::uint32_t flags = 1) {
        write_raw(join({little_endian(number, flags, static_cast<std::uint32_t>(payload.size())),
                        payload}),
                  files);
        return settle();
    }

    /// Everything that the device has sent.
    [[nodiscard]] Bytes received() const {
        Bytes bytes(4096);
        const ssize_t size = ::recv(front_end_.get(), bytes.data(), bytes.size(), MSG_DONTWAIT);
        bytes.resize(size < 0 ? 0 : static_cast<std::size_t>(size));
        return bytes;
    }

    /// Version 1 with the reply flag.
    static Bytes reply(std::uint32_t number, const Bytes& payload) {
        return join(
            {little_endian(number, 5U, static_cast<std::uint32_t>(payload.size())), payload});
    }

    [[nodiscard]] std::span<std::uint8_t> queue_memory(std::uint32_t queue) const {
        return memory_.bytes().subspan(queue * kQueueSpace, kQueueSpace);
    }
    [[nodiscard]] void* ring(std::uint32_t queue) const { return queue_memory(queue).data(); }
    static std::uint64_t buffer(std::uint32_t queue, std::uint64_t offset = 0) {
        return (queue * kQueueSpace) + kBufferOffset + offset;
    }

    void share_memory() {
        const nic::UniqueFd file = memory_.file();
        const Bytes table =
            join({u32(1, 0), little_endian(std::uint64_t{0}, std::uint64_t{kQueues * kQueueSpace},
                                           kUserBase, std::uint64_t{0})});
        EXPECT_TRUE(request(kSetMemTable, table, {file.get()}));
    }

    void start_queue(std::uint32_t queue, std::uint32_t base) {
        const std::uint64_t start = kUserBase + (queue * kQueueSpace);
        const std::uint64_t used = start + ring_used_offset(ring(queue), kRingSize);
        const std::uint64_t available = start + ring_available_offset(ring(queue), kRingSize);
        EXPECT_TRUE(request(kSetVringNum, u32(queue, kRingSize)));
        EXPECT_TRUE(request(kSetVringBase, u32(queue, base)));
        EXPECT_TRUE(request(
            kSetVringAddr,
            join({u32(queue, 0), little_endian(start, used, available, std::uint64_t{0})})));
        kicks_.at(queue) = nic::UniqueFd{::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)};
        calls_.at(queue) = nic::UniqueFd{::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)};
        EXPECT_TRUE(
            request(kSetVringKick, little_endian(std::uint64_t{queue}), {kicks_.at(queue).get()}));
        EXPECT_TRUE(
            request(kSetVringCall, little_endian(std::uint64_t{queue}), {calls_.at(queue).get()}));
    }

    /// The start sequence of QEMU 10.2: every enable follows all base and kick
    /// messages, and the control queue comes last.
    void start(std::uint64_t features = linux_features, std::uint32_t base = 0) {
        EXPECT_TRUE(request(kSetFeatures, little_endian(features | kProtocolFeaturesBit)));
        share_memory();
        for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
            start_queue(queue, base);
        }
        for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
            EXPECT_TRUE(request(kSetVringEnable, u32(queue, 1)));
        }
    }

    bool kick(std::uint32_t queue) {
        const std::uint64_t one = 1;
        EXPECT_EQ(::write(kicks_.at(queue).get(), &one, sizeof(one)), 8);
        return settle();
    }

    [[nodiscard]] std::uint64_t notifications(std::uint32_t queue) const {
        std::uint64_t count = 0;
        const ssize_t size = ::read(calls_.at(queue).get(), &count, sizeof(count));
        return size < 0 ? 0 : count;
    }

    [[nodiscard]] unsigned used(std::uint32_t queue) const {
        return ring_used_index(ring(queue), kRingSize);
    }

    /// Descriptor 0 has the bytes, and descriptor 1 has room for the status.
    void post_command(const Bytes& command) const {
        std::ranges::copy(command, queue_memory(kControl).subspan(kBufferOffset).begin());
        queue_memory(kControl)[kBufferOffset + 0x800] = 0xEE;
        ring_describe(ring(kControl), kRingSize, 0, buffer(kControl),
                      static_cast<std::uint32_t>(command.size()), linux_next, 1);
        ring_describe(ring(kControl), kRingSize, 1, buffer(kControl, 0x800), 1, linux_write, 0);
        ring_publish(ring(kControl), kRingSize, 0);
    }
    [[nodiscard]] int status() const { return queue_memory(kControl)[kBufferOffset + 0x800]; }

    void post_receive_buffer(std::uint32_t length = 0x600) const {
        ring_describe(ring(0), kRingSize, 0, buffer(0), length, linux_write, 0);
        ring_publish(ring(0), kRingSize, 0);
    }

    void post_frame(std::uint32_t queue, const Bytes& frame) const {
        const Bytes packet = join({Bytes(linux_net_header_size), frame});
        std::ranges::copy(packet, queue_memory(queue).subspan(kBufferOffset).begin());
        ring_describe(ring(queue), kRingSize, 0, buffer(queue),
                      static_cast<std::uint32_t>(packet.size()), 0, 0);
        ring_publish(ring(queue), kRingSize, 0);
    }

    [[nodiscard]] auto count(std::string_view event) const {
        const std::string wanted = R"("event":")" + std::string{event} + '"';
        return std::ranges::count_if(
            records_, [&](const std::string& line) { return line.contains(wanted); });
    }
    [[nodiscard]] bool recorded(std::string_view line) const {
        return std::ranges::contains(records_, line);
    }

    support::SharedMemory memory_{kQueues * kQueueSpace};
    nic::UniqueFd front_end_;
    int device_socket_ = -1;
    std::array<nic::UniqueFd, kQueues> kicks_;
    std::array<nic::UniqueFd, kQueues> calls_;
    std::vector<std::string> records_;
    std::optional<nic::FixedDevice> device_;
};

// The echo request that peer_test.cpp works out by hand, with sequence number 5.
Bytes echo_request() {
    return from_hex(
        "024e4943ff02 024e49430001 0800 45000020 00014000 4001 26da 0a000001 0a000002"
        "0800 2100 1234 0005 61626364");
}
Bytes echo_reply() {
    return from_hex(
        "024e49430001 024e4943ff02 0800 45000020 00014000 4001 26da 0a000002 0a000001"
        "0000 2900 1234 0005 61626364");
}

TEST_F(FixedDeviceTest, OffersExactlyTheFeaturesOfHif01) {
    EXPECT_TRUE(request(kGetFeatures, {}));
    EXPECT_EQ(received(), reply(1, little_endian(linux_features | kProtocolFeaturesBit)));
}

// VHU-01: MQ is bit 0, REPLY_ACK bit 3, BACKEND_REQ bit 5 and CONFIG bit 9.
TEST_F(FixedDeviceTest, OffersExactlyTheProtocolFeaturesOfVhu01) {
    EXPECT_TRUE(request(kGetProtocolFeatures, {}));
    EXPECT_EQ(received(), reply(15, little_endian(std::uint64_t{0x229})));
    EXPECT_TRUE(request(kSetProtocolFeatures, little_endian(std::uint64_t{0x229})));
    EXPECT_FALSE(request(kSetProtocolFeatures, little_endian(std::uint64_t{0x22B})));
}

TEST_F(FixedDeviceTest, HasNineQueues) {
    EXPECT_TRUE(request(kGetQueueNum, {}));
    EXPECT_EQ(received(), reply(17, little_endian(std::uint64_t{9})));
}

// The table "Configuration space" with the factory address, link up and P = 4.
TEST_F(FixedDeviceTest, HasTheConfigurationSpaceOfTheSpecification) {
    const Bytes config = from_hex("024e49430001 0100 0400 0000 ffffffff ff 28 8000 3f000000");
    ASSERT_EQ(config.size(), 24);
    EXPECT_TRUE(request(kGetConfig, join({little_endian(0U, 24U, 0U), Bytes(24)})));
    EXPECT_EQ(received(), reply(24, join({little_endian(0U, 24U, 0U), config})));
    EXPECT_TRUE(request(kGetConfig, join({little_endian(6U, 4U, 0U), Bytes(4)})));
    EXPECT_EQ(received(), reply(24, join({little_endian(6U, 4U, 0U), from_hex("0100 0400")})));
}

TEST_F(FixedDeviceTest, AcknowledgesWhenAsked) {
    EXPECT_TRUE(request(kSetOwner, {}));
    EXPECT_EQ(received(), Bytes{});
    EXPECT_TRUE(request(kSetOwner, {}, {}, 1U | kNeedReply));
    EXPECT_EQ(received(), reply(3, little_endian(std::uint64_t{0})));
}

TEST_F(FixedDeviceTest, RefusesFeaturesThatItDidNotOffer) {
    EXPECT_TRUE(request(kSetFeatures, little_endian(linux_features | kProtocolFeaturesBit)));
    EXPECT_FALSE(request(kSetFeatures, little_endian(linux_features | kProtocolFeaturesBit | 1U)));
}

TEST_F(FixedDeviceTest, AnswersAControlCommandAndRecordsIt) {
    start();
    EXPECT_EQ(count("driver_ready"), 1);
    post_command(from_hex("01 01 021122334455"));
    EXPECT_TRUE(kick(kControl));
    EXPECT_EQ(status(), 0);
    EXPECT_EQ(used(kControl), 1);
    EXPECT_EQ(ring_used_length(ring(kControl), kRingSize, 0), 1);
    EXPECT_EQ(notifications(kControl), 1);
    EXPECT_TRUE(
        recorded(R"({"event":"control","class":1,"command":1,"length":6,"data":"021122334455"})"));
}

TEST_F(FixedDeviceTest, AnswersAPing) {
    start();
    post_receive_buffer();
    post_frame(1, echo_request());
    EXPECT_TRUE(kick(1));
    EXPECT_EQ(used(1), 1);
    EXPECT_EQ(ring_used_length(ring(1), kRingSize, 0), 0);
    // RNG-04 and RNG-05: 12 + 46 bytes, and a header with num_buffers 1.
    EXPECT_EQ(used(0), 1);
    EXPECT_EQ(ring_used_length(ring(0), kRingSize, 0), 58);
    Bytes header(linux_net_header_size);
    header.at(linux_num_buffers_offset) = 1;
    const auto delivered = queue_memory(0).subspan(kBufferOffset, 58);
    EXPECT_EQ(Bytes(delivered.begin(), delivered.end()), join({header, echo_reply()}));
    EXPECT_EQ(notifications(0), 1);
    EXPECT_TRUE(
        recorded(R"({"event":"echo_request","identifier":4660,"sequence":5,"delivered":true})"));
}

TEST_F(FixedDeviceTest, EveryTransmitQueueReachesThePeer) {
    start();
    for (const std::uint32_t queue : {1U, 3U, 5U, 7U}) {
        post_receive_buffer();
        post_frame(queue, echo_request());
        EXPECT_TRUE(kick(queue));
        EXPECT_EQ(used(queue), 1) << queue;
    }
    EXPECT_EQ(used(0), 4);
}

TEST_F(FixedDeviceTest, RecordsAnAnswerThatFindsNoReceiveBuffer) {
    start();
    post_frame(1, echo_request());
    EXPECT_TRUE(kick(1));
    EXPECT_EQ(used(1), 1);
    EXPECT_TRUE(
        recorded(R"({"event":"echo_request","identifier":4660,"sequence":5,"delivered":false})"));
}

TEST_F(FixedDeviceTest, AShortReceiveBufferGetsNothing) {
    start();
    post_receive_buffer(57);
    post_frame(1, echo_request());
    EXPECT_TRUE(kick(1));
    EXPECT_EQ(used(0), 1);
    EXPECT_EQ(ring_used_length(ring(0), kRingSize, 0), 0);
    EXPECT_EQ(queue_memory(0)[kBufferOffset + linux_num_buffers_offset], 0);
}

// VHU-06: chains wait until every queue is host-enabled.
TEST_F(FixedDeviceTest, ServesNothingBeforeTheLastQueueIsEnabled) {
    EXPECT_TRUE(request(kSetFeatures, little_endian(linux_features | kProtocolFeaturesBit)));
    share_memory();
    for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
        start_queue(queue, 0);
    }
    for (std::uint32_t queue = kQueues; queue-- > 1;) {
        EXPECT_TRUE(request(kSetVringEnable, u32(queue, 1)));
    }
    post_command(from_hex("00 00 01"));
    EXPECT_TRUE(kick(kControl));
    EXPECT_EQ(used(kControl), 0);
    EXPECT_TRUE(request(kSetVringEnable, u32(0, 1)));
    EXPECT_EQ(used(kControl), 1);
}

// HIF-03: VERSION_1, CTRL_VQ and MQ are needed. The others may be left out.
TEST_F(FixedDeviceTest, GivesNoServiceWithoutANeededFeature) {
    for (std::uint64_t bit = 1; bit != 0; bit <<= 1U) {
        if ((linux_features & bit) == 0) {
            continue;
        }
        records_.clear();
        connect();
        start(linux_features & ~bit);
        EXPECT_EQ(count("driver_ready"), (linux_needed_features & bit) == 0 ? 1 : 0) << bit;
    }
}

// VHU-04 and VHU-05: a stop reports the next index. With that base the queue
// goes on, and base 0 of the control queue is a new start.
TEST_F(FixedDeviceTest, StopsAndResumesAndRestarts) {
    start();
    post_command(from_hex("00 00 01"));
    EXPECT_TRUE(kick(kControl));
    static_cast<void>(received());
    EXPECT_TRUE(request(kSetVringEnable, u32(kControl, 0)));
    EXPECT_TRUE(request(kGetVringBase, u32(kControl, 0)));
    EXPECT_EQ(received(), reply(11, u32(kControl, 1)));

    post_command(from_hex("00 00 00"));
    EXPECT_TRUE(kick(kControl));
    EXPECT_EQ(used(kControl), 1);  // a stopped queue is left alone

    start_queue(kControl, 1);
    EXPECT_TRUE(request(kSetVringEnable, u32(kControl, 1)));
    EXPECT_EQ(used(kControl), 2);  // the chain from the pause
    EXPECT_EQ(count("driver_ready"), 1);

    EXPECT_TRUE(request(kGetVringBase, u32(kControl, 0)));
    std::ranges::fill(queue_memory(kControl), 0);
    start_queue(kControl, 0);
    EXPECT_TRUE(request(kSetVringEnable, u32(kControl, 1)));
    EXPECT_EQ(count("control_queue_base"), 3);
    EXPECT_TRUE(recorded(R"({"event":"control_queue_base","value":1})"));
    EXPECT_EQ(count("driver_ready"), 2);
}

TEST_F(FixedDeviceTest, TheBaseOfAQueueThatNeverRanIsKept) {
    EXPECT_TRUE(request(kSetVringBase, u32(3, 77)));
    EXPECT_TRUE(request(kGetVringBase, u32(3, 0)));
    EXPECT_EQ(received(), reply(11, u32(3, 77)));
}

TEST_F(FixedDeviceTest, RefusesANewBaseForARunningQueue) {
    start();
    EXPECT_FALSE(request(kSetVringBase, u32(0, 5)));
}

// RNG-16: 12 readable bytes for a frame, 2 readable and 1 writable for a command.
TEST_F(FixedDeviceTest, ChecksTheSizeOfAChain) {
    start();
    ring_describe(ring(1), kRingSize, 0, buffer(1), 12, 0, 0);
    ring_publish(ring(1), kRingSize, 0);
    EXPECT_TRUE(kick(1));
    EXPECT_EQ(used(1), 1);
    ring_describe(ring(1), kRingSize, 0, buffer(1), 11, 0, 0);
    ring_publish(ring(1), kRingSize, 0);
    EXPECT_TRUE(kick(1));
    EXPECT_EQ(used(1), 1);
    EXPECT_TRUE(recorded(R"({"event":"ring_error","queue":1,"cause":"7"})"));

    post_command(from_hex("00 00"));
    EXPECT_TRUE(kick(kControl));
    EXPECT_EQ(used(kControl), 1);
    post_command(from_hex("00"));
    EXPECT_TRUE(kick(kControl));
    EXPECT_EQ(used(kControl), 1);
    EXPECT_TRUE(recorded(R"({"event":"ring_error","queue":8,"cause":"7"})"));

    ring_describe(ring(0), kRingSize, 0, buffer(0), 0x600, 0, 0);  // not writable
    ring_publish(ring(0), kRingSize, 0);
    post_frame(3, echo_request());
    EXPECT_TRUE(kick(3));
    EXPECT_TRUE(recorded(R"({"event":"ring_error","queue":0,"cause":"7"})"));
}

TEST_F(FixedDeviceTest, ABadChainStopsOnlyItsQueue) {
    start();
    post_command(from_hex("00 00 01"));
    ring_describe(ring(1), kRingSize, 0, kQueues * kQueueSpace, 64, 0, 0);
    ring_publish(ring(1), kRingSize, 0);
    EXPECT_TRUE(kick(1));
    EXPECT_TRUE(recorded(R"({"event":"ring_error","queue":1,"cause":"4"})"));
    EXPECT_TRUE(kick(1));
    EXPECT_EQ(count("ring_error"), 1);
    EXPECT_TRUE(kick(kControl));
    EXPECT_EQ(used(kControl), 1);
}

TEST_F(FixedDeviceTest, ARingOutsideGuestMemoryIsRecorded) {
    EXPECT_TRUE(request(kSetFeatures, little_endian(linux_features | kProtocolFeaturesBit)));
    start();  // correct first, then queue 1 gets addresses that nothing maps
    EXPECT_TRUE(request(kSetVringAddr, join({u32(1, 0), Bytes(32)})));
    EXPECT_TRUE(kick(1));
    EXPECT_TRUE(
        recorded(R"({"event":"ring_error","queue":1,"cause":"ring outside guest memory"})"));
}

TEST_F(FixedDeviceTest, AcceptsAMessageInPieces) {
    const Bytes whole = join({little_endian(17U, 1U, 0U), little_endian(1U, 1U, 0U)});
    for (const std::uint8_t byte : whole) {
        write_raw({byte});
        EXPECT_TRUE(settle());
    }
    EXPECT_EQ(received(), join({reply(17, little_endian(std::uint64_t{9})),
                                reply(1, little_endian(linux_features | kProtocolFeaturesBit))}));
}

TEST_F(FixedDeviceTest, AnEndInsideAMessageIsRecorded) {
    write_raw(little_endian(17U, 1U));
    EXPECT_TRUE(settle());
    front_end_ = nic::UniqueFd{};
    EXPECT_FALSE(settle());
    EXPECT_TRUE(recorded(R"({"event":"disconnect","reason":"closed inside a message"})"));
}

TEST_F(FixedDeviceTest, RefusesWrongFileDescriptors) {
    const nic::UniqueFd file = memory_.file();
    const int one = file.get();
    EXPECT_FALSE(request(kGetFeatures, {}, {one}));
    connect();
    EXPECT_FALSE(request(kSetVringKick, little_endian(std::uint64_t{0})));
    connect();
    EXPECT_FALSE(request(kSetVringKick, little_endian(std::uint64_t{0}), {one, one}));
    connect();
    // More than any message may have. The kernel cuts the list.
    EXPECT_FALSE(request(kGetFeatures, {}, {one, one, one, one, one, one, one, one, one, one}));
    EXPECT_TRUE(recorded(R"({"event":"disconnect","reason":"too many file descriptors"})"));
    connect();
    EXPECT_FALSE(request(kSetVringKick, little_endian(std::uint64_t{0x100})));
}

TEST_F(FixedDeviceTest, AKickDescriptorThatIsNoCounterEndsTheConnection) {
    start();
    std::array<int, 2> ends{};
    ASSERT_EQ(::pipe(ends.data()), 0);
    const nic::UniqueFd reader{ends[0]};
    nic::UniqueFd writer{ends[1]};
    EXPECT_TRUE(request(kGetVringBase, u32(1, 0)));
    EXPECT_TRUE(request(kSetVringKick, little_endian(std::uint64_t{1}), {reader.get()}));
    writer = nic::UniqueFd{};  // from now on the pipe is always readable, and empty
    errno = EAGAIN;            // left behind by some earlier call
    EXPECT_FALSE(settle());
}

TEST_F(FixedDeviceTest, LeavesNoFileDescriptorOpen) {
    const auto open_files = [] {
        return std::distance(std::filesystem::directory_iterator{"/proc/self/fd"}, {});
    };
    device_.reset();
    const auto before = open_files();
    connect();
    start();
    EXPECT_TRUE(request(kSetBackendReqFd, {}, {device_socket_}));
    for (std::uint32_t queue = 0; queue < kQueues; ++queue) {
        EXPECT_TRUE(request(kGetVringBase, u32(queue, 0)));
    }
    start();
    device_.reset();
    kicks_ = {};
    calls_ = {};
    EXPECT_EQ(open_files(), before);
}

}  // namespace
