#pragma once

#include <atomic>
#include <cstdint>

/// The three orders of rule VHU-07. Ring indices and flags in guest memory are
/// accessed through these functions only. No test can show a weak barrier, so a
/// change here needs the review of docs/verification/ring-order-review.md again.
namespace nic {

/// Acquire: ring entries and descriptors that the index covers are read later.
[[nodiscard]] inline std::uint16_t read_available_index(std::uint16_t& index) {
    return std::atomic_ref{index}.load(std::memory_order_acquire);
}

/// Release: the used element was written earlier.
inline void write_used_index(std::uint16_t& index, std::uint16_t value) {
    std::atomic_ref{index}.store(value, std::memory_order_release);
}

/// Call it after write_used_index(). The full barrier keeps the read of the flags
/// behind that write, which not even x86 does by itself.
[[nodiscard]] inline std::uint16_t read_available_flags(std::uint16_t& flags) {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    return std::atomic_ref{flags}.load(std::memory_order_relaxed);
}

/// The used index, read once at START. The driver has set it up before the message that enabled
/// the queue, and only the device writes it since. So it needs no order.
[[nodiscard]] inline std::uint16_t read_used_index(std::uint16_t& index) {
    return std::atomic_ref{index}.load(std::memory_order_relaxed);
}

}  // namespace nic
