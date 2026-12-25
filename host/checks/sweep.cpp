#include "host/checks/sweep.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "host/checks/check.hpp"
#include "host/checks/spec.hpp"
#include "interface/registers.h"

namespace nic::checks {
namespace {

struct LevelRead {
    std::size_t index = 0;
    std::uint32_t value = 0;
};

struct Level {
    std::string name;
    std::uint32_t event = 0;
    std::optional<std::uint32_t> expected;
    std::uint32_t pending_register = REG_EV_PENDING;
    std::uint32_t pending_bit = 0;
    std::vector<LevelRead> reads;
};

class Sweep {
  public:
    explicit Sweep(std::span<const Access> accesses) : accesses_{accesses} {}

    void judge(const Level& level) {
        if (level.reads.empty()) {
            report(level.name, "read in the sweep", "not read");
            return;
        }
        const bool certain = level.expected && std::ranges::all_of(level.reads, [&](auto read) {
                                 return read.value != *level.expected;
                             });
        const auto differing = std::ranges::find_if(level.reads, [&](auto read) {
            return !level.expected || read.value != *level.expected;
        });
        if (differing == level.reads.end()) {
            return;
        }
        std::size_t pending_reads = 0;
        std::size_t clear_reads = 0;
        for (std::size_t i = differing->index + 1; i < accesses_.size(); ++i) {
            const Access& access = accesses_[i];
            if (!access.write && access.address == spec::reg(level.pending_register)) {
                ++pending_reads;
                clear_reads += (access.value & level.pending_bit) == 0 ? 1U : 0U;
            }
        }
        if (certain && pending_reads == 0) {
            report(level.name, "its pending bit is read after a level that differs",
                   std::format("{} for {}, then no read of the pending bit", hex(differing->value),
                               hex(*level.expected)));
        }
        if (clear_reads != 0) {
            result_.possible |= spec::bit(level.event);
        }
        if (certain && clear_reads != 0 && clear_reads == pending_reads) {
            result_.certain |= spec::bit(level.event);
        }
    }

    [[nodiscard]] std::vector<LevelRead> reads_of(std::uint32_t address) const {
        std::vector<LevelRead> reads;
        for (std::size_t i = 0; i < accesses_.size(); ++i) {
            if (!accesses_[i].write && accesses_[i].address == address) {
                reads.push_back({.index = i, .value = accesses_[i].value});
            }
        }
        return reads;
    }

    /// Whether TBL_OLDEST equals TBL_GEN, as known after each read of either.
    [[nodiscard]] std::vector<LevelRead> table_reads() const {
        std::vector<LevelRead> reads;
        std::optional<std::uint32_t> oldest;
        std::optional<std::uint32_t> newest;
        for (std::size_t i = 0; i < accesses_.size(); ++i) {
            const Access& access = accesses_[i];
            const bool is_oldest = access.address == spec::reg(REG_TBL_OLDEST);
            if (access.write || (!is_oldest && access.address != spec::reg(REG_TBL_GEN))) {
                continue;
            }
            (is_oldest ? oldest : newest) = access.value;
            if (oldest && newest) {
                reads.push_back({.index = i, .value = *oldest == *newest ? 1U : 0U});
            }
        }
        return reads;
    }

    [[nodiscard]] SweepResult result() && { return std::move(result_); }

  private:
    void report(std::string field, std::string expected, std::string actual) {
        if (!result_.problem) {
            result_.problem = SweepProblem{.field = std::move(field),
                                           .expected = std::move(expected),
                                           .actual = std::move(actual)};
        }
    }

    std::span<const Access> accesses_;
    SweepResult result_;
};

}  // namespace

SweepResult judge_sweep(std::span<const Access> accesses, const LastService& last,
                        std::uint32_t queues) {
    Sweep sweep{accesses};
    const auto single = [&](std::string name, std::uint32_t event, std::uint32_t offset,
                            std::optional<std::uint32_t> expected) {
        sweep.judge({.name = std::move(name),
                     .event = event,
                     .expected = expected,
                     .pending_bit = spec::bit(event),
                     .reads = sweep.reads_of(spec::reg(offset))});
    };
    single("ERR_STICKY", EVENT_FATAL, REG_ERR_STICKY, 0);
    single("HOST_STATE", EVENT_HOST, REG_HOST_STATE, last.host_state);
    for (std::uint32_t queue = 0; queue < queues; ++queue) {
        const auto of_queue = [&](std::string_view name, std::uint32_t offset,
                                  std::optional<std::uint32_t> expected) {
            sweep.judge({.name = std::format("{} of queue {}", name, queue),
                         .event = EVENT_QUEUE,
                         .expected = expected,
                         .pending_register = REG_QUEUE_PENDING,
                         .pending_bit = 1U << queue,
                         .reads = sweep.reads_of(spec::queue_reg(queue, offset))});
        };
        of_queue("Q_STATE", REG_Q_STATE, last.queue_state.at(queue));
        of_queue("Q_HOST", REG_Q_HOST, last.queue_host.at(queue));
    }
    single("CC_STATE", EVENT_CTRL, REG_CC_STATE, last.command_state);
    single("CC_SEQ", EVENT_CTRL, REG_CC_SEQ, last.command_number);
    sweep.judge({.name = "TBL_OLDEST equals TBL_GEN",
                 .event = EVENT_TABLE,
                 .expected = last.table_idle,
                 .pending_bit = spec::bit(EVENT_TABLE),
                 .reads = sweep.table_reads()});
    single("MB_STATE", EVENT_MBOX, REG_MB_STATE, last.mailbox_state);
    single("LINK_STATE", EVENT_LINK, REG_LINK_STATE, last.link_state);
    single("LINK_RATE", EVENT_LINK, REG_LINK_RATE, last.link_rate);
    return std::move(sweep).result();
}

}  // namespace nic::checks
