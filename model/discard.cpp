// Chains that ABORT and FORCE give up, and the operations that go on without them. QUE-04 and
// QUE-07 to QUE-09 of docs/spec/device-interface.md.

#include <algorithm>
#include <cstdint>
#include <utility>

#include "interface/observation.hpp"
#include "model/hardware.hpp"
#include "model/virtqueue.hpp"

namespace nic {

/// By QUE-08. The next index goes back when the queue is HALTED.
void Hardware::discard(std::uint32_t queue, const FetchedChain& chain) {
    VirtQueue& own = state_.queues.at(queue);
    ++own.discarded;
    if (chain.returning) {
        --own.used;  // Its element has a place, but the used index does not cover it.
    }
    record(Observed::discard, queue, 0, chain.number);
    if (chain.frame) {
        drop(*chain.frame, Counter::rx_discard);
    } else if (queue != control_queue()) {
        count(Counter::tx_discard);
    }
}

/// QUE-09: gives up each chain that has nothing in progress. Outside ABORTING it does nothing.
void Hardware::discard_idle_chains(std::uint32_t queue) {
    VirtQueue& own = state_.queues.at(queue);
    if (own.state != QueueState::aborting) {
        return;
    }
    const auto idle = [](const FetchedChain& chain) {
        return chain.work != Work::executing &&
               std::ranges::none_of(chain.operations, &Operation::unfinished);
    };
    for (auto found = std::ranges::find_if(own.chains, idle); found != own.chains.end();
         found = std::ranges::find_if(own.chains, idle)) {
        const FetchedChain chain = std::move(*found);
        own.chains.erase(found);
        discard(queue, chain);
        if (own.chains.empty()) {
            report_used_chains(queue, chain.ring);
            finish_stop(queue);
        }
    }
}

/// FORCE. In ABORTING at least one chain is in flight.
void Hardware::discard_all_chains(std::uint32_t queue) {
    const auto chains = std::exchange(state_.queues.at(queue).chains, {});
    for (const FetchedChain& chain : chains) {
        fence(queue, chain);
        discard(queue, chain);
    }
    report_used_chains(queue, chains.back().ring);
}

void Hardware::fence(std::uint32_t queue, const FetchedChain& chain) {
    for (const DmaStep step : {DmaStep::data, DmaStep::status, DmaStep::element, DmaStep::index}) {
        const Operation& operation = chain.operation(step);
        if (operation.unfinished) {
            state_.fenced.push_back(
                {.queue = queue, .chain = chain.number, .step = step, .end_ns = operation.end_ns});
        }
    }
}

/// QUE-04. False if FORCE has fenced no such operation, or if it is over.
bool Hardware::finish_fenced(std::uint64_t chain, DmaStep step) {
    const auto found = std::ranges::find_if(state_.fenced, [&](const FencedOperation& operation) {
        return operation.chain == chain && operation.step == step;
    });
    if (found == state_.fenced.end()) {
        return false;
    }
    record(Observed::dma_end, found->queue, std::to_underlying(step) | NO_EFFECT, chain);
    state_.fenced.erase(found);
    return true;
}

void Hardware::end_fenced_operations() {
    std::erase_if(state_.fenced, [this](const FencedOperation& operation) {
        if (operation.end_ns > state_.now_ns) {
            return false;
        }
        record(Observed::dma_end, operation.queue, std::to_underlying(operation.step) | NO_EFFECT,
               operation.chain);
        return true;
    });
}

}  // namespace nic
