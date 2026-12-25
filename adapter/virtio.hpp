#pragma once

#include <cstddef>
#include <cstdint>

/// Numbers and layouts of virtio 1.3 that the device uses. The tests take their
/// numbers from the Linux headers, so a mistake here shows as a difference.
namespace nic::virtio {

/// Feature bits.
inline constexpr unsigned kNetMac = 5;
inline constexpr unsigned kNetStatus = 16;
inline constexpr unsigned kNetCtrlVq = 17;
inline constexpr unsigned kNetCtrlRx = 18;
inline constexpr unsigned kNetCtrlVlan = 19;
inline constexpr unsigned kNetMq = 22;
inline constexpr unsigned kNetCtrlMacAddr = 23;
inline constexpr unsigned kVersion1 = 32;
inline constexpr unsigned kNetNotfCoal = 53;
inline constexpr unsigned kNetRss = 60;

struct Descriptor {
    std::uint64_t address = 0;
    std::uint32_t length = 0;
    std::uint16_t flags = 0;
    std::uint16_t next = 0;
};
static_assert(sizeof(Descriptor) == 16);

inline constexpr std::uint16_t kDescriptorNext = 1;
inline constexpr std::uint16_t kDescriptorWrite = 2;
inline constexpr std::uint16_t kDescriptorIndirect = 4;

struct UsedElement {
    std::uint32_t head = 0;
    std::uint32_t length = 0;
};
static_assert(sizeof(UsedElement) == 8);

/// In the flags of the available ring.
inline constexpr std::uint16_t kNoInterrupt = 1;

inline constexpr std::size_t kDescriptorAlignment = 16;
inline constexpr std::size_t kAvailableAlignment = 2;
inline constexpr std::size_t kUsedAlignment = 4;

/// The header in front of each frame.
struct NetHeader {
    std::uint8_t flags = 0;
    std::uint8_t gso_type = 0;
    std::uint16_t hdr_len = 0;
    std::uint16_t gso_size = 0;
    std::uint16_t csum_start = 0;
    std::uint16_t csum_offset = 0;
    std::uint16_t num_buffers = 0;
};
static_assert(sizeof(NetHeader) == 12);

/// Class and command in front of the data of a control command.
inline constexpr std::size_t kControlHeader = 2;
inline constexpr std::uint8_t kControlOk = 0;

}  // namespace nic::virtio
