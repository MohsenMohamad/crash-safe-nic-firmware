#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

/// Rings, chains, limiter, wire and counters, from docs/spec/host-interface.md, Rings, and
/// docs/spec/device-interface.md, Queue registers, alone. Times are in ns.
namespace nic::reference {

/// Guest memory that the device may use: regions that do not overlap.
struct Region {
    std::uint64_t address = 0;  ///< Guest address of the first byte.
    std::span<const std::byte> bytes;
};

class Memory {
  public:
    explicit Memory(std::vector<Region> regions) : regions_{std::move(regions)} {}

    /// The bytes of a range that lies in one region.
    [[nodiscard]] std::optional<std::span<const std::byte>> find(std::uint64_t address,
                                                                 std::uint64_t size) const;
    /// A little-endian value, or 0 outside the regions.
    [[nodiscard]] std::uint16_t load16(std::uint64_t address) const;
    [[nodiscard]] std::uint32_t load32(std::uint64_t address) const;
    [[nodiscard]] std::uint64_t load64(std::uint64_t address) const;

  private:
    [[nodiscard]] std::uint64_t load(std::uint64_t address, std::uint32_t size) const;

    std::vector<Region> regions_;
};

enum class Direction : std::uint8_t { receive, transmit, control };
/// The control queue is the last one. Below it even queues receive.
[[nodiscard]] Direction direction_of(std::uint32_t queue, std::uint32_t pairs);

/// The virtqueue, in guest addresses.
struct Rings {
    std::uint64_t descriptors = 0;
    std::uint64_t available = 0;
    std::uint64_t used = 0;
    std::uint16_t size = 0;

    [[nodiscard]] std::uint16_t slot(std::uint16_t index) const { return index % size; }
    [[nodiscard]] std::uint64_t used_element(std::uint16_t index) const {
        return used + 4 + (std::uint64_t{8} * slot(index));
    }
    /// Flags, index, elements and the word behind them.
    [[nodiscard]] std::uint64_t used_bytes() const { return 6 + (std::uint64_t{8} * size); }
};

struct Buffer {
    std::uint64_t address = 0;
    std::uint32_t length = 0;
};

struct Chain {
    std::uint16_t head = 0;
    std::vector<Buffer> readable;
    std::vector<Buffer> writable;

    [[nodiscard]] std::uint64_t readable_bytes() const;
    [[nodiscard]] std::uint64_t writable_bytes() const;
};

/// RNG-10 to RNG-16. The values are the cause codes.
enum class Cause : std::uint8_t {
    none,
    pending_count,
    index,
    chain_length,
    address,
    indirect,
    order,
    size,
};
[[nodiscard]] std::string_view rule_of(Cause cause);

/// What a queue finds that looks at its ring: a chain, a cause, or neither if the ring is
/// empty.
struct Look {
    Cause cause = Cause::none;
    std::optional<Chain> chain;
};
[[nodiscard]] Look look_at(const Memory& memory, const Rings& rings, Direction direction,
                           std::uint16_t next);

inline constexpr std::uint32_t kHeaderBytes = 12;
inline constexpr std::uint32_t kShortestFrame = 14;
inline constexpr std::uint32_t kLongestFrame = 1'518;

/// `size` bytes of the readable buffers from `offset` on, or fewer if there are no more.
[[nodiscard]] std::vector<std::uint8_t> gather(const Memory& memory, const Chain& chain,
                                               std::uint64_t offset, std::uint64_t size);
/// Header and frame as the driver gets them (RNG-05).
[[nodiscard]] std::vector<std::uint8_t> received_bytes(std::span<const std::uint8_t> frame);

/// How a chain ends without ABORT and FORCE. The end decides what the used element holds
/// and what is counted.
enum class End : std::uint8_t { delivered, buffer_size, sent, tx_length, tx_link, completed };

/// Whether the chain has room for header and frame.
[[nodiscard]] End end_of_receive(const Chain& chain, std::uint64_t frame_bytes);
/// `link_up` counts at the moment at which the frame is ready.
[[nodiscard]] End end_of_transmit(const Chain& chain, bool link_up);
/// The frame of a TX chain, without its header.
[[nodiscard]] std::uint64_t transmit_length(const Chain& chain);
/// RNG-04.
[[nodiscard]] std::uint32_t used_length(End end, std::uint64_t frame_bytes);

/// Numbered like the table of counters.
enum class Counter : std::uint8_t {
    rx_received,
    rx_delivered,
    rx_length,
    rx_link,
    rx_mode,
    rx_vlan,
    rx_queue,
    rx_no_buffer,
    rx_buffer_size,
    rx_discard,
    rx_ring_error,
    tx_fetched,
    tx_sent,
    tx_length,
    tx_link,
    tx_discard,
};
inline constexpr std::size_t kCounters = 16;
[[nodiscard]] std::string_view name(Counter counter);

/// The counters and Q_BYTES, modulo 2^32 (BEH-03, BEH-04, BEH-06).
class Counters {
  public:
    explicit Counters(std::uint32_t queues) : bytes_(queues) {}

    void add(Counter counter) { ++values_.at(static_cast<std::size_t>(counter)); }
    /// A chain of this queue ends.
    void end(std::uint32_t queue, End end, std::uint64_t frame_bytes);

    [[nodiscard]] std::uint32_t value(Counter counter) const {
        return values_.at(static_cast<std::size_t>(counter));
    }
    [[nodiscard]] std::uint32_t bytes(std::uint32_t queue) const { return bytes_.at(queue); }

  private:
    std::array<std::uint32_t, kCounters> values_{};
    std::vector<std::uint32_t> bytes_;
};

/// The limiter of a TX queue (DEV-08). It counts in millionths of a bit, so nothing is
/// rounded.
class Bucket {
  public:
    static constexpr std::uint32_t kDepth = 3'036;  ///< Q_BURST at power-on.

    void fill(std::uint64_t now_ns);
    void set_rate(std::uint64_t now_ns, std::uint32_t kbit);
    void set_depth(std::uint64_t now_ns, std::uint32_t bytes);
    void take(std::uint64_t now_ns, std::uint64_t bytes);

    [[nodiscard]] bool passes(std::uint64_t now_ns, std::uint64_t bytes) const;
    /// The first time from now on at which a frame of this length passes. Nothing if it
    /// never does with this rate and depth.
    [[nodiscard]] std::optional<std::uint64_t> passes_at(std::uint64_t now_ns,
                                                         std::uint64_t bytes) const;

  private:
    [[nodiscard]] std::uint64_t tokens(std::uint64_t now_ns) const;
    [[nodiscard]] std::uint64_t room() const;
    void settle(std::uint64_t now_ns);

    std::uint32_t rate_ = 0;
    std::uint32_t depth_ = kDepth;
    std::uint64_t tokens_ = 0;
    std::uint64_t since_ns_ = 0;
};

/// How long a frame occupies the wire.
[[nodiscard]] std::uint64_t wire_ns(std::uint64_t frame_bytes, std::uint32_t rate_kbit);
/// DEV-09: the first ready queue behind the one that the wire served last. `ready` has one
/// bit for each queue and is not 0. `last` is empty after power-on.
[[nodiscard]] std::uint32_t next_on_the_wire(std::uint32_t ready,
                                             std::optional<std::uint32_t> last);

}  // namespace nic::reference
