#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <vector>

#include "host/reference/settings.hpp"

/// What a control command does, from docs/spec/host-interface.md.
namespace nic::reference {

using Bytes = std::span<const std::uint8_t>;

enum class Kind : std::uint8_t {
    promisc,
    allmulti,
    mac_table_set,
    mac_addr_set,
    vlan_add,
    vlan_del,
    vq_pairs_set,
    rss_config,
    coal_tx_set,
    coal_rx_set,
    unknown_command,
    unknown_class,
};
[[nodiscard]] std::string_view name(Kind kind);
/// The kind that the first two bytes name.
[[nodiscard]] Kind kind_of(Bytes command);

/// What can be wrong with a command. The columns of X-01 in docs/verification/plan.md.
enum class Fault : std::uint8_t {
    wrong_length,
    wrong_value,
    wrapping_count,  ///< The length is right modulo 2^32 only.
    missing_feature,
    unknown_code,
};
[[nodiscard]] std::string_view name(Fault fault);

/// The status that the command must return.
struct Verdict {
    Kind kind = Kind::unknown_class;
    std::set<Fault> faults;
    /// The rule that decides: that of the fault, or of the effect if there is none.
    std::string_view rule;

    [[nodiscard]] bool ok() const { return faults.empty(); }
    [[nodiscard]] std::uint32_t status() const { return ok() ? 0 : 1; }
};

/// `command` holds all bytes that the host sent, also those behind the window.
/// `features` is the negotiated set.
[[nodiscard]] Verdict judge(Bytes command, std::uint64_t features, const Limits& limits);

/// The settings after a command that returns OK.
[[nodiscard]] Settings apply(Bytes command, const Settings& before, const Limits& limits);

/// The two counts of a legal MAC_TABLE_SET that fits the window.
struct ListCounts {
    std::uint64_t unicast = 0;
    std::uint64_t multicast = 0;
};
[[nodiscard]] ListCounts list_counts(Bytes command);

/// The settings over time. While a command is in the slot, the old settings are legal
/// and, if it returns OK, the new ones too. After its completion one set is legal.
class Model {
  public:
    explicit Model(const Limits& limits)
        : limits_{limits}, settings_{reset_settings(limits, kFactoryAddress)} {}

    struct Execution {
        Verdict verdict;
        Settings after;
    };

    const Execution& post(Bytes command, std::uint64_t features);
    /// The status is visible to the host.
    void complete();
    /// The control queue is aborted. The driver never learns the status. The settings stay as
    /// the last COMMIT has left them.
    void drop(bool committed);
    /// RESET_DONE. A pending command is dropped, and the address stays (RST-03, RST-04).
    void reset();

    [[nodiscard]] const std::optional<Execution>& pending() const { return pending_; }
    [[nodiscard]] const Settings& settings() const { return settings_; }
    [[nodiscard]] std::vector<Settings> legal() const;
    [[nodiscard]] const Limits& limits() const { return limits_; }

  private:
    Limits limits_;
    Settings settings_;
    std::optional<Execution> pending_;
};

}  // namespace nic::reference
