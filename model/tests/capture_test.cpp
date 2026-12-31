// The bytes of a packet capture, by docs/automation.md.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <vector>

#include "interface/testbench.hpp"
#include "model/tests/frames.hpp"

namespace nic {
namespace {

using Bytes = std::vector<std::uint8_t>;

class CaptureFile : public testing::Test {
  public:
    /// What the file has got since the last call.
    Bytes take() {
        const std::string text = file_.str();
        file_.str({});
        Bytes bytes(text.size());
        std::ranges::transform(text, bytes.begin(),
                               [](char byte) { return static_cast<std::uint8_t>(byte); });
        return bytes;
    }

    std::ostringstream file_;
    std::unique_ptr<Capture> capture_ = make_capture(file_);
};

/// The example of the document.
TEST_F(CaptureFile, FirstFrame) {
    EXPECT_EQ(take(),
              (Bytes{0x4d, 0x3c, 0xb2, 0xa1, 0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
                     0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00}));
    capture_->received(25'000'000, std::vector(60, std::byte{0xAB}));
    const Bytes header{0x00, 0x00, 0x00, 0x00, 0x40, 0x78, 0x7d, 0x01,
                       0x3c, 0x00, 0x00, 0x00, 0x3c, 0x00, 0x00, 0x00};
    EXPECT_EQ(take(), joined(header, Bytes(60, 0xAB)));
}

/// 305,419,896.999999999 s with a frame of 258 bytes, and the frame without bytes.
TEST_F(CaptureFile, EveryByteOfTheHeader) {
    static_cast<void>(take());
    Bytes frame(258);
    frame.front() = 0x80;
    frame.back() = 0x0A;
    capture_->sent(305'419'896'999'999'999, std::as_bytes(std::span{frame}));
    const Bytes header{0x78, 0x56, 0x34, 0x12, 0xff, 0xc9, 0x9a, 0x3b,
                       0x02, 0x01, 0x00, 0x00, 0x02, 0x01, 0x00, 0x00};
    EXPECT_EQ(take(), joined(header, frame));
    capture_->received(1'000'000'000, {});
    EXPECT_EQ(take(), (Bytes{1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0}));
}

}  // namespace
}  // namespace nic
