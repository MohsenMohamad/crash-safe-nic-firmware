#include "adapter/process_record.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "adapter/peer.hpp"
#include "adapter/split_ring.hpp"
#include "adapter/virtio.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic {
namespace {

constexpr std::size_t kLongestFrame = 1'518;
constexpr std::size_t kLongestCommand = 4'096;  // That the record holds.

/// Whether the entry is about this register of any queue.
bool is_queue_register(std::uint32_t address, std::uint32_t offset, std::size_t queues) {
    const std::uint32_t place = address - REGISTER_BASE - REG_QUEUE_BASE;
    return place / REG_QUEUE_STRIDE < queues && place % REG_QUEUE_STRIDE == offset;
}

/// What is in the first writable byte, which every control chain has.
unsigned first_writable(const Chain& chain) {
    const auto found = std::ranges::find_if(
        chain.writable, [](std::span<const std::uint8_t> bytes) { return !bytes.empty(); });
    return found == chain.writable.end() ? 0 : found->front();
}

std::string hex(std::span<const std::uint8_t> bytes) {
    std::string text;
    for (const std::uint8_t byte : bytes) {
        std::format_to(std::back_inserter(text), "{:02x}", byte);
    }
    return text;
}

}  // namespace

void ProcessRecord::add(std::string_view event, std::string_view fields) {
    lines_.push_back(
        std::format(R"({{"event":"{}"{}{}}})", event, fields.empty() ? "" : ",", fields));
}

void ProcessRecord::flush(const LineSink& sink) {
    for (const std::string& line : std::exchange(lines_, {})) {
        sink(line);
    }
}

void ProcessRecord::add_queues() {
    for (std::size_t queue = 0; queue < counts_.size(); ++queue) {
        const Counts& counts = counts_.at(queue);
        add("queue", std::format(R"("queue":{},"fetched":{},"returned":{},"discarded":{})", queue,
                                 counts.fetched, counts.returned, counts.discarded));
    }
}

void ProcessRecord::observe(const Observation& entry) {
    const std::uint32_t control = static_cast<std::uint32_t>(counts_.size()) - 1;
    switch (entry.kind) {
        case Observed::level:
            if (entry.value != 0 && is_queue_register(entry.address, REG_Q_ERR, counts_.size())) {
                add("ring_error",
                    std::format(R"("queue":{},"cause":"{}")",
                                (entry.address - REGISTER_BASE - REG_QUEUE_BASE) / REG_QUEUE_STRIDE,
                                entry.value));
            }
            break;
        case Observed::dma_begin:
            if (entry.guest == frame_.chain &&
                entry.value == std::to_underlying(DmaStep::element) &&
                frame_.bytes > sizeof(virtio::NetHeader) + kLongestFrame) {
                add("frame_too_long");
            }
            break;
        case Observed::dma_end:
            if (entry.address == control && entry.value == std::to_underlying(DmaStep::data)) {
                read_command();
            }
            break;
        case Observed::guest_write:
            // The status is the only byte that a control chain gets.
            if (entry.address == control && entry.value == 1 && command_.chain) {
                add("control", std::format(R"({},"status":{})", command_.fields,
                                           first_writable(*command_.chain)));
            }
            break;
        case Observed::used_index:
            ++counts_.at(entry.address).returned;
            break;
        case Observed::discard:
            ++counts_.at(entry.address).discarded;
            break;
        case Observed::classify_end:
        case Observed::frame_end:
            end_frame(entry);
            break;
        default:
            break;
    }
}

void ProcessRecord::fetched(const Observation& entry, const std::optional<Chain>& chain) {
    ++counts_.at(entry.address).fetched;
    if (entry.address == counts_.size() - 1) {
        command_ = {.chain = chain, .fields = {}};
    } else if (entry.address % 2 == 1) {
        frame_ = {.chain = entry.guest, .bytes = chain ? readable_size(*chain) : 0};
    }
}

/// The command has just been read by the device, so its bytes are still there.
void ProcessRecord::read_command() {
    if (!command_.chain) {
        return;
    }
    const auto bytes = read_bytes(*command_.chain, kLongestCommand);
    command_.fields =
        std::format(R"("class":{},"command":{},"length":{},"data":"{}")", bytes.at(0), bytes.at(1),
                    readable_size(*command_.chain) - virtio::kControlHeader,
                    hex(std::span{bytes}.subspan(virtio::kControlHeader)));
}

void ProcessRecord::answer_sent(std::uint32_t frame, const PeerAnswer::Echo& echo) {
    echoes_[frame] = echo;
}

/// A frame ends with its classification or later. Only answers to a ping are of interest.
void ProcessRecord::end_frame(const Observation& entry) {
    if (entry.kind == Observed::classify_end && entry.value < DROP_BASE) {
        return;
    }
    const auto found = echoes_.find(entry.address);
    if (found == echoes_.end()) {
        return;
    }
    add("echo_request",
        std::format(R"("identifier":{},"sequence":{},"delivered":{})", found->second.identifier,
                    found->second.sequence, entry.value < DROP_BASE));
    echoes_.erase(found);
}

}  // namespace nic
