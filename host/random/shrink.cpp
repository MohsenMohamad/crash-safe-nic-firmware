#include "host/random/shrink.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "host/checks/limits.hpp"
#include "host/checks/spec.hpp"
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
        // Each kind of step can make room for another one.
        std::optional<std::uint64_t> before;
        while (steps_ != before && best_.runs < limit_) {
            before = steps_;
            remove_operations();
            change_operations();
            change_beginning();
        }
        return std::move(best_);
    }

  private:
    /// Keeps the candidate if it still fails like the original.
    bool keep(Episode candidate) {
        if (best_.runs >= limit_ || candidate == best_.episode) {
            return false;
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

    /// Removes blocks, from half of the episode down to one operation.
    void remove_operations() {
        for (std::size_t block = std::max<std::size_t>(size() / 2, 1); block > 0; block /= 2) {
            // From the end, because the operations there depend on those before them.
            std::size_t end = size();
            while (end > 0 && best_.runs < limit_) {
                const std::size_t begin = end - std::min(block, end);
                Episode candidate = best_.episode;
                candidate.operations.erase(
                    candidate.operations.begin() + static_cast<std::ptrdiff_t>(begin),
                    candidate.operations.begin() + static_cast<std::ptrdiff_t>(end));
                (void)keep(std::move(candidate));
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

    static ByteString* bytes_of(Operation& operation) {
        if (auto* command = std::get_if<SendCommand>(&operation.action)) {
            return &command->bytes;
        }
        auto* frame = std::get_if<SendFrame>(&operation.action);
        return frame == nullptr ? nullptr : &frame->bytes;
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
