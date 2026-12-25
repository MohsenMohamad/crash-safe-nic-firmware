#include "adapter/peer.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>

#include "support.hpp"

namespace {

using support::Bytes;
using support::from_hex;
using support::join;

// The guest is 10.0.0.1 with the factory MAC address of the device. The peer is
// 10.0.0.2 with 02:4e:49:43:ff:02.
const std::string kGuestMac = "024e49430001";
const std::string kPeerMac = "024e4943ff02";
const std::string kBroadcast = "ffffffffffff";

// RFC 826: Ethernet, IPv4, address lengths 6 and 4, operation, sender, target.
Bytes arp_request(const std::string& destination = kBroadcast,
                  const std::string& target = "0a000002") {
    return from_hex(destination + kGuestMac + "0806" + "0001 0800 06 04 0001" + kGuestMac +
                    "0a000001" + "000000000000" + target);
}

TEST(Peer, AnswersAnArpRequestForItsAddress) {
    const auto answer = nic::answer_as_peer(arp_request());
    ASSERT_TRUE(answer);
    EXPECT_FALSE(answer->echo);
    EXPECT_EQ(answer->frame, from_hex(kGuestMac + kPeerMac + "0806" + "0001 0800 06 04 0002" +
                                      kPeerMac + "0a000002" + kGuestMac + "0a000001"));
    EXPECT_TRUE(nic::answer_as_peer(arp_request(kPeerMac)));
}

TEST(Peer, IgnoresArpForOthers) {
    EXPECT_FALSE(nic::answer_as_peer(arp_request(kBroadcast, "0a000003")));
    EXPECT_FALSE(nic::answer_as_peer(arp_request("024e4943ff03")));
    Bytes reply = arp_request();
    reply.at(21) = 2;
    EXPECT_FALSE(nic::answer_as_peer(reply));
}

// An echo request with 4 data bytes "abcd", worked by hand.
// IP header: 4500 + 0020 + 0001 + 4000 + 4001 + 0a00 + 0001 + 0a00 + 0002 = d925,
// and the complement is 26da.
// ICMP request: 0800 + 1234 + 0005 + 6162 + 6364 = deff, and the complement is 2100.
// ICMP reply: the type is 0, so the sum is d6ff, and the complement is 2900.
const std::string kIpRequest = "45000020 00014000 4001 26da 0a000001 0a000002";
const std::string kIpReply = "45000020 00014000 4001 26da 0a000002 0a000001";

Bytes echo_request() {
    return from_hex(kPeerMac + kGuestMac + "0800" + kIpRequest + "0800 2100 1234 0005 61626364");
}

TEST(Peer, AnswersAnEchoRequest) {
    const auto answer = nic::answer_as_peer(echo_request());
    ASSERT_TRUE(answer);
    EXPECT_EQ(answer->frame,
              from_hex(kGuestMac + kPeerMac + "0800" + kIpReply + "0000 2900 1234 0005 61626364"));
    ASSERT_TRUE(answer->echo);
    EXPECT_EQ(answer->echo->identifier, 0x1234);
    EXPECT_EQ(answer->echo->sequence, 5);
}

TEST(Peer, LeavesOutThePaddingOfAShortFrame) {
    const auto answer = nic::answer_as_peer(join({echo_request(), Bytes(14, 0xEE)}));
    ASSERT_TRUE(answer);
    EXPECT_EQ(answer->frame, nic::answer_as_peer(echo_request())->frame);
}

TEST(Peer, IgnoresEveryCutFrame) {
    for (const Bytes& whole : {arp_request(), echo_request()}) {
        for (std::size_t length = 0; length < whole.size(); ++length) {
            Bytes cut = whole;
            cut.resize(length);
            EXPECT_FALSE(nic::answer_as_peer(cut)) << length;
        }
    }
}

// Each byte of the request is under a checksum, or decides whom it is for.
TEST(Peer, IgnoresAnEchoRequestWithOneWrongByte) {
    for (std::size_t at = 0; at < echo_request().size(); ++at) {
        const bool sender_mac = at >= 6 && at < 12;
        Bytes wrong = echo_request();
        wrong.at(at) ^= 0x01U;
        EXPECT_EQ(nic::answer_as_peer(wrong).has_value(), sender_mac) << at;
    }
}

struct Header {
    std::string name;
    std::string ip;
};

class WrongHeader : public testing::TestWithParam<Header> {};

// All of these have a correct checksum. Only the named field is wrong.
INSTANTIATE_TEST_SUITE_P(
    Fields, WrongHeader,
    testing::Values(Header{"Version", "55000020 00014000 4001 16da 0a000001 0a000002"},
                    Header{"HeaderLength", "44000020 00014000 4001 27da 0a000001 0a000002"},
                    Header{"TotalLengthLong", "45000021 00014000 4001 26d9 0a000001 0a000002"},
                    Header{"TotalLengthShort", "4500001b 00014000 4001 26df 0a000001 0a000002"},
                    Header{"MoreFragments", "45000020 00012000 4001 46da 0a000001 0a000002"},
                    Header{"FragmentOffset", "45000020 00010001 4001 66d9 0a000001 0a000002"},
                    Header{"Protocol", "45000020 00014000 4011 26ca 0a000001 0a000002"},
                    Header{"Destination", "45000020 00014000 4001 26d9 0a000001 0a000003"}),
    [](const auto& test) { return test.param.name; });

TEST_P(WrongHeader, IsIgnored) {
    EXPECT_FALSE(nic::answer_as_peer(
        from_hex(kPeerMac + kGuestMac + "0800" + GetParam().ip + "0800 2100 1234 0005 61626364")));
}

}  // namespace
