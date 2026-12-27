// Whole messages out of a stream.

#include "adapter/vhost_socket.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>

#include "adapter/vhost_message.hpp"
#include "model/tests/front_end.hpp"

namespace nic {
namespace {

class Socket : public testing::Test {
  public:
    /// The next message, nothing if there is none or an error.
    std::optional<VhostSocket::Incoming> take() { return socket_.receive().value_or(std::nullopt); }

    FrontEnd front_end_;
    VhostSocket socket_{front_end_.take_other_end()};
};

TEST_F(Socket, NothingThere) {
    const auto received = socket_.receive();
    ASSERT_TRUE(received.has_value());
    EXPECT_FALSE(received->has_value());
}

TEST_F(Socket, MessageInPieces) {
    const Bytes bytes =
        FrontEnd::message(Request::set_vring_num, FrontEnd::payload(std::uint32_t{3}, 256U));
    for (std::size_t i = 0; i + 1 < bytes.size(); ++i) {
        front_end_.send_bytes(std::span{bytes}.subspan(i, 1));
        const auto received = socket_.receive();
        ASSERT_TRUE(received.has_value());
        EXPECT_FALSE(received->has_value());
    }
    front_end_.send_bytes(std::span{bytes}.last(1));
    const auto received = take();
    ASSERT_TRUE(received.has_value());
    const Message& message = received->message;
    EXPECT_EQ(message.request, Request::set_vring_num);
    EXPECT_FALSE(message.needs_reply);
    EXPECT_EQ(std::get<VringState>(message.body).queue, 3);
    EXPECT_EQ(std::get<VringState>(message.body).value, 256);
}

TEST_F(Socket, DescriptorsStayWithTheirMessage) {
    const Signal signal;
    front_end_.send(Request::set_vring_kick, FrontEnd::payload(std::uint64_t{1}),
                    std::array{signal.file()});
    front_end_.send(Request::set_vring_kick, FrontEnd::payload(std::uint64_t{2}),
                    std::array{signal.file()});
    for (std::uint32_t queue = 1; queue <= 2; ++queue) {
        const auto received = take();
        ASSERT_TRUE(received.has_value());
        EXPECT_EQ(std::get<VringFile>(received->message.body).queue, queue);
        EXPECT_EQ(received->files.size(), 1);
    }
}

TEST_F(Socket, EndOfTheConnection) {
    front_end_.close();
    EXPECT_EQ(socket_.receive().error(), "closed");
}

TEST_F(Socket, EndInsideAMessage) {
    front_end_.send_bytes(Bytes(5));
    EXPECT_TRUE(socket_.receive().has_value());
    front_end_.close();
    EXPECT_EQ(socket_.receive().error(), "closed inside a message");
}

TEST_F(Socket, PayloadThatIsTooLong) {
    front_end_.send_bytes(FrontEnd::payload(1U, FrontEnd::VERSION, 0x10000U));
    EXPECT_EQ(socket_.receive().error(), "payload too long");
}

TEST_F(Socket, Reply) {
    EXPECT_TRUE(socket_.send(make_reply(Request::get_queue_num, std::uint64_t{9})).has_value());
    EXPECT_EQ(front_end_.reply(Request::get_queue_num), FrontEnd::payload(std::uint64_t{9}));
    front_end_.close();
    EXPECT_FALSE(socket_.send(make_reply(Request::get_queue_num, std::uint64_t{9})).has_value());
}

}  // namespace
}  // namespace nic
