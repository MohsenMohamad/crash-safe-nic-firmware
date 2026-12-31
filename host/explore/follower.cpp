#include "host/explore/follower.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

#include "host/checks/spec.hpp"
#include "interface/observation.hpp"
#include "interface/registers.h"

namespace nic::explore {

void Follower::grow_old() {
    for (Queue& queue : queues_) {
        for (std::vector<Chain>* const chains : {&queue.chains, &queue.fenced}) {
            for (Chain& chain : *chains) {
                std::ranges::replace(chain.steps, Progress::begun, Progress::stuck);
            }
        }
    }
}

void Follower::show_state(std::uint32_t queue, std::uint32_t state) {
    Queue& at = queues_.at(queue);
    if (at.state != state &&
        (state == checks::spec::kHalted || state == checks::spec::kDisabled ||
         at.state == checks::spec::kHalted || at.state == checks::spec::kDisabled)) {
        at.unreported = 0;
    }
    at.state = state;
}

void Follower::end_step(const Observation& entry) {
    Queue& at = queues_.at(entry.address);
    const std::uint32_t step = entry.value & ~std::uint32_t{NO_EFFECT};
    for (std::vector<Chain>* chains : {&at.chains, &at.fenced}) {
        const auto chain = std::ranges::find(*chains, entry.guest, &Chain::number);
        if (chain != chains->end()) {
            chain->steps.at(step) = Progress::over;
        }
    }
    std::erase_if(at.fenced, [](const Chain& chain) {
        return std::ranges::none_of(chain.steps, is_under_way);
    });
}

void Follower::observe(const Observation& entry) {
    switch (entry.kind) {
        case Observed::pass_begin:
            ++passes_;
            break;
        case Observed::wait_begin:
            waits_ = true;
            break;
        case Observed::wait_end:
            waits_ = false;
            break;
        case Observed::fault:
            fault_ = fault_.value_or(entry);
            break;
        case Observed::level:
            if (const auto queue = checks::spec::queue_register(
                    entry.address, static_cast<std::uint32_t>(queues_.size()));
                queue && queue->offset == REG_Q_STATE) {
                show_state(queue->queue, entry.value);
            }
            break;
        case Observed::classify_begin:
            generation_ = entry.value;
            break;
        case Observed::fetch:
            // Behind `classify_end`, and before the entry of any other frame.
            queues_.at(entry.address)
                .chains.push_back({.number = entry.guest,
                                   .steps = {},
                                   .generation = std::exchange(generation_, std::nullopt)});
            break;
        case Observed::classify_end:
            generation_ = entry.value < DROP_BASE ? generation_ : std::nullopt;
            break;
        case Observed::dma_begin: {
            auto& chains = queues_.at(entry.address).chains;
            const auto chain = std::ranges::find(chains, entry.guest, &Chain::number);
            if (chain != chains.end()) {
                chain->steps.at(entry.value) = Progress::begun;
            }
            break;
        }
        case Observed::dma_end:
            end_step(entry);
            break;
        case Observed::used_index: {
            Queue& at = queues_.at(entry.address);
            std::erase_if(at.chains,
                          [&](const Chain& chain) { return chain.number == entry.guest; });
            ++at.unreported;
            break;
        }
        case Observed::discard: {
            Queue& at = queues_.at(entry.address);
            const auto chain = std::ranges::find(at.chains, entry.guest, &Chain::number);
            if (chain != at.chains.end()) {
                if (std::ranges::any_of(chain->steps, is_under_way)) {
                    at.fenced.push_back(*chain);
                }
                at.chains.erase(chain);
            }
            break;
        }
        case Observed::available_flags:
            queues_.at(entry.address).unreported = 0;
            break;
        case Observed::frame_end:
            generation_.reset();
            break;
        default:
            break;
    }
}

}  // namespace nic::explore
