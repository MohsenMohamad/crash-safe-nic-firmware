#include "host/random/shrink.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <utility>
#include <variant>
#include <vector>

#include "host/checks/limits.hpp"
#include "host/checks/spec.hpp"
#include "host/random/driver.hpp"
#include "host/random/operation.hpp"
#include "host/random/player.hpp"
#include "interface/testbench.hpp"

namespace nic::random {
namespace {

constexpr std::uint64_t kAllFeatures =
    (std::uint64_t{checks::spec::kFeaturesHigh} << 32U) | checks::spec::kFeaturesLow;

class Shrinker {
  public:
    Shrinker(const Card& card, const Episode& episode, const Played& played, std::uint64_t runs)
        : card_{&card},
          wanted_{signature(played.failure)},
          limit_{runs},
          best_{.episode = episode, .played = played} {}

    [[nodiscard]] Shrunk run() && {
        cut_end();
        // Without them the numbers of the chains no longer matter so much.
        change_rings();
        // Each kind of step can make room for another one.
        std::optional<std::uint64_t> before;
        while (steps_ != before && best_.runs < limit_) {
            before = steps_;
            remove_operations();
            change_operations();
            change_beginning();
            change_rings();
        }
        return std::move(best_);
    }

  private:
    /// Keeps the candidate if it still fails like the original.
    bool keep(Episode candidate) {
        if (best_.runs >= limit_ || candidate == best_.episode) {
            return false;
        }
        const auto& numbers = checks::spec::numbers(card_->profile);
        for (const Operation& operation : candidate.operations) {
            const auto* chains = std::get_if<OfferChains>(&operation.action);
            if (chains != nullptr && !is_legal(*chains, numbers)) {
                return false;
            }
        }
        ++best_.runs;
        Played played = play(*card_, candidate);
        if (played.state != State::fail || signature(played.failure) != wanted_) {
            return false;
        }
        // What was not reached does not belong to the failure.
        candidate.operations.resize(
            std::min<std::size_t>(candidate.operations.size(), played.steps));
        best_.episode = std::move(candidate);
        best_.played = std::move(played);
        ++steps_;
        return true;
    }

    [[nodiscard]] std::size_t size() const { return best_.episode.operations.size(); }

    /// Finds the shortest beginning that fails, as long as a longer one does too.
    void cut_end() {
        std::size_t passes = 0;
        while (passes < size() && best_.runs < limit_) {
            const std::size_t middle = passes + ((size() - passes) / 2);
            Episode candidate = best_.episode;
            candidate.operations.resize(middle);
            if (!keep(std::move(candidate))) {
                passes = middle + 1;
            }
        }
    }

    /// The best episode without these operations. `chains` is how many chains fewer there are
    /// then in front of those that later operations name.
    [[nodiscard]] Episode without(std::size_t begin, std::size_t end, std::uint64_t chains) const {
        Episode candidate = best_.episode;
        auto& operations = candidate.operations;
        operations.erase(operations.begin() + static_cast<std::ptrdiff_t>(begin),
                         operations.begin() + static_cast<std::ptrdiff_t>(end));
        for (Operation& operation : operations | std::views::drop(begin)) {
            if (std::uint64_t* chain = chain_of(operation)) {
                *chain -= std::min(*chain, chains);
            }
        }
        return candidate;
    }

    static std::uint64_t* chain_of(Operation& operation) {
        if (auto* stick = std::get_if<Stick>(&operation.action)) {
            return &stick->chain;
        }
        auto* finish = std::get_if<FinishDma>(&operation.action);
        return finish == nullptr ? nullptr : &finish->chain;
    }

    /// How many chains these operations offer, if a later one names a chain. Otherwise 0.
    [[nodiscard]] std::uint64_t chains_in(std::size_t begin, std::size_t end) {
        auto& operations = best_.episode.operations;
        if (std::ranges::none_of(operations | std::views::drop(end), [](Operation& operation) {
                return chain_of(operation) != nullptr;
            })) {
            return 0;
        }
        std::uint64_t chains = 0;
        for (std::size_t i = begin; i < end; ++i) {
            const auto* offer = std::get_if<OfferChains>(&operations[i].action);
            chains += offer == nullptr ? 0 : offer->copies;
        }
        return chains;
    }

    /// Removes blocks, from half of the episode down to one operation.
    void remove_operations() {
        for (std::size_t block = std::max<std::size_t>(size() / 2, 1); block > 0; block /= 2) {
            // From the end, because the operations there depend on those before them.
            std::size_t end = size();
            while (end > 0 && best_.runs < limit_) {
                const std::size_t begin = end - std::min(block, end);
                if (!keep(without(begin, end, 0))) {
                    if (const std::uint64_t chains = chains_in(begin, end); chains != 0) {
                        (void)keep(without(begin, end, chains));
                    }
                }
                end = std::min(begin, size());
            }
        }
    }

    /// Tries a change of one operation.
    bool change(std::size_t place, const std::function<void(Operation&)>& edit) {
        // Checked before the copy, which takes most of the time once the runs are used up.
        if (place >= size() || best_.runs >= limit_) {
            return false;
        }
        Episode candidate = best_.episode;
        edit(candidate.operations[place]);
        return keep(std::move(candidate));
    }

    /// Tries 0, and then half as long as that works.
    void lower(std::size_t place, const std::function<std::uint64_t*(Operation&)>& find) {
        bool again = change(place, [&](Operation& operation) {
            if (std::uint64_t* value = find(operation)) {
                *value = 0;
            }
        });
        again = !again;
        while (again) {
            again = change(place, [&](Operation& operation) {
                if (std::uint64_t* value = find(operation)) {
                    *value /= 2;
                }
            });
        }
    }

    void change_operations() {
        for (std::size_t place = 0; place < size(); ++place) {
            remove_decision(place);
            lower(place, [](Operation& operation) { return &operation.run_ns; });
            const auto of_frame = [](std::uint64_t SendFrame::* member) {
                return [member](Operation& operation) -> std::uint64_t* {
                    auto* frame = std::get_if<SendFrame>(&operation.action);
                    return frame == nullptr ? nullptr : &(frame->*member);
                };
            };
            lower(place, of_frame(&SendFrame::delay_ns));
            lower(place, of_frame(&SendFrame::classify_ns));
            change_chains(place);
            change_bytes(place);
        }
    }

    /// Without a decision the action comes between two passes. Otherwise at the earliest
    /// access that fails.
    void remove_decision(std::size_t place) {
        const auto access = [&]() -> std::uint32_t {
            const auto& decision = best_.episode.operations[place].place;
            return decision ? decision->access : 0;
        };
        if (place >= size() || access() == 0 ||
            change(place, [](Operation& operation) { operation.place.reset(); })) {
            return;
        }
        for (std::uint32_t step = access() / 2; step > 0;) {
            const bool lower = step < access() && change(
                                                      place,
                                                      [&](Operation& operation) {
                                                          if (operation.place) {
                                                              operation.place->access -= step;
                                                          }
                                                      });
            step = lower ? step : step / 2;
        }
    }

    using ChainStep = std::function<void(OfferChains&)>;
    bool edit_chains(std::size_t place, const ChainStep& step) {
        return change(place, [&](Operation& operation) {
            if (auto* chains = std::get_if<OfferChains>(&operation.action)) {
                step(*chains);
            }
        });
    }
    [[nodiscard]] std::size_t pieces_at(std::size_t place) const {
        const auto* chains = place < size()
                                 ? std::get_if<OfferChains>(&best_.episode.operations[place].action)
                                 : nullptr;
        return chains == nullptr ? 0 : chains->pieces.size();
    }

    /// Fewer and simpler chains.
    void change_chains(std::size_t place) {
        if (place < size() &&
            std::holds_alternative<BringUp>(best_.episode.operations[place].action)) {
            (void)change(place, [](Operation& operation) {
                operation.action = BringUp{.features = kAllFeatures};
            });
            return;
        }
        (void)edit_chains(place, [](OfferChains& chains) { chains.copies = 1; });
        if (!edit_chains(place, [](OfferChains& chains) {
                chains.cause = 0;
                chains.variant = 0;
            })) {
            (void)edit_chains(place, [](OfferChains& chains) { chains.variant = 0; });
        }
        change_pieces(place);
    }

    void change_pieces(std::size_t place) {
        // One descriptor for each direction, and the bytes that the command has.
        (void)edit_chains(place, [](OfferChains& chains) {
            std::array<std::uint32_t, 2> sizes{};
            for (const Piece& piece : chains.pieces) {
                sizes.at(piece.writable ? 1 : 0) += piece.size;
            }
            chains.pieces.clear();
            for (const bool writable : {false, true}) {
                if (const std::uint32_t bytes = sizes.at(writable ? 1 : 0); bytes != 0) {
                    chains.pieces.push_back({.size = bytes, .writable = writable});
                }
            }
        });
        for (std::size_t piece = pieces_at(place); piece > 0; --piece) {
            if (piece <= pieces_at(place)) {
                (void)edit_chains(place, [&](OfferChains& chains) {
                    chains.pieces.erase(chains.pieces.begin() +
                                        static_cast<std::ptrdiff_t>(piece - 1));
                });
            }
        }
        for (std::size_t piece = 0; piece < pieces_at(place); ++piece) {
            while (edit_chains(place,
                               [&](OfferChains& chains) { chains.pieces.at(piece).size /= 2; })) {
            }
        }
    }

    static ByteString* bytes_of(Operation& operation) {
        if (auto* chains = std::get_if<OfferChains>(&operation.action)) {
            return &chains->bytes;
        }
        if (auto* command = std::get_if<SendCommand>(&operation.action)) {
            return &command->bytes;
        }
        auto* frame = std::get_if<SendFrame>(&operation.action);
        return frame == nullptr ? nullptr : &frame->bytes;
    }

    /// The chain of a command gets shorter with it.
    static void shorten(Operation& operation, std::size_t cut) {
        if (auto* chains = std::get_if<OfferChains>(&operation.action)) {
            for (Piece& piece : chains->pieces) {
                if (!piece.writable && piece.size >= cut) {
                    piece.size -= static_cast<std::uint32_t>(cut);
                    return;
                }
            }
        }
    }

    /// Shorter first, and then zeros in blocks, from half of the bytes down to one.
    void change_bytes(std::size_t place) {
        if (place >= size() || bytes_of(best_.episode.operations[place]) == nullptr) {
            return;
        }
        const std::size_t smallest =
            std::holds_alternative<SendCommand>(best_.episode.operations[place].action)
                ? checks::kCommandBytes.smallest
                : 0;
        const auto length = [&] { return bytes_of(best_.episode.operations[place])->size(); };
        for (std::size_t cut = length() - smallest; cut > 0;) {
            const bool shorter =
                cut <= length() - smallest && change(place, [&](Operation& operation) {
                    bytes_of(operation)->resize(length() - cut);
                    shorten(operation, cut);
                });
            cut = shorter ? cut : cut / 2;
        }
        for (std::size_t block = length(); block > 0; block /= 2) {
            for (std::size_t begin = 0; begin < length(); begin += block) {
                (void)change(place, [&](Operation& operation) {
                    ByteString& bytes = *bytes_of(operation);
                    std::fill_n(bytes.begin() + static_cast<std::ptrdiff_t>(begin),
                                std::min(block, bytes.size() - begin), std::uint8_t{0});
                });
            }
        }
    }

    void change_rings() {
        const auto set = [&](std::uint32_t RingPlan::* member) {
            Episode candidate = best_.episode;
            if (candidate.beginning.rings) {
                (*candidate.beginning.rings).*member = 0;
                (void)keep(std::move(candidate));
            }
        };
        set(&RingPlan::latencies);
        set(&RingPlan::base);
    }

    void change_beginning() {
        const auto set = [&](auto Beginning::* member, auto value) {
            Episode candidate = best_.episode;
            candidate.beginning.*member = value;
            (void)keep(std::move(candidate));
        };
        set(&Beginning::features, kAllFeatures);
        for (const auto member : {&Beginning::time_us, &Beginning::tbl_gen, &Beginning::cc_seq}) {
            set(member, std::uint32_t{0});
        }
    }

    const Card* card_;
    Failure wanted_;
    std::uint64_t limit_;
    std::uint64_t steps_ = 0;
    Shrunk best_;
};

}  // namespace

Shrunk shrink(const Card& card, const Episode& episode, const Played& played, std::uint64_t runs) {
    return Shrinker{card, episode, played, runs}.run();
}

}  // namespace nic::random
