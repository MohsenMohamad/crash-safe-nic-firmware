#pragma once

#include <cstdint>
#include <limits>

namespace nic {

/// A time that is never reached.
inline constexpr std::uint64_t NEVER = std::numeric_limits<std::uint64_t>::max();

/// The token bucket of DEV-08. It counts in millionths of a bit, so the rate in kbit/s is what
/// flows in per nanosecond, and every number is exact.
class Bucket {
  public:
    static constexpr std::uint32_t POWER_ON_DEPTH = 3'036;

    [[nodiscard]] std::uint32_t rate() const { return rate_kbit_; }
    [[nodiscard]] std::uint32_t depth() const { return depth_bytes_; }

    void fill(std::uint64_t now_ns);
    /// Applies from now on. What flowed in before stays.
    void set_rate(std::uint32_t rate_kbit, std::uint64_t now_ns);
    /// Cuts what the new depth does not hold, and adds nothing.
    void set_depth(std::uint32_t depth_bytes, std::uint64_t now_ns);

    /// Takes the tokens of a frame, if there are enough.
    [[nodiscard]] bool take(std::uint32_t frame_bytes, std::uint64_t now_ns);
    /// The first whole nanosecond at which the bucket holds a frame, or NEVER.
    [[nodiscard]] std::uint64_t ready_ns(std::uint32_t frame_bytes) const;

  private:
    void flow_until(std::uint64_t now_ns);

    std::uint32_t rate_kbit_ = 0;
    std::uint32_t depth_bytes_ = POWER_ON_DEPTH;
    std::uint64_t tokens_ = 0;  ///< At `since_ns_`.
    std::uint64_t since_ns_ = 0;
};

}  // namespace nic
