#Checks

What judges a run of the device: the [reference model](../reference/settings.hpp) and
the [checks](../../docs/verification/plan.md#continuous-checks). For the rows, and for
the random host, which needs only this page and the headers it names. The authors of the
firmware and of the device model do not read this directory
([handoffs](../../docs/handoff/README.md)).

## A judged card

[judged.hpp](judged.hpp) puts every check around a card. A `JudgedMachine` is used like
the `nic::Machine` of [testbench.hpp](../../interface/testbench.hpp): each call reaches
the checks and then the card. So the reference model steps by itself, and nobody tells
it what was sent.

```cpp
#include "host/checks/judged.hpp"

nic::checks::Coverage total;

nic::checks::JudgedMachine card{profile,           options,    {.stage = 2, .left_out = {}},
                                nic::make_machine, &scheduler, &observer};
card.set_driver_ok(features);
card.post_command(bytes);
card.run_until(time_ns);
// ... the episode, then the shutdown
const std::string open = card.unfinished();
const auto violations = card.finish();
total.add(card.coverage());
```

| Part | Meaning |
| --- | --- |
| `Judgement` | `stage`: the lower one of the stages that firmware and device model have, from the CMake property `NIC_STAGE`. `left_out` stays empty |
| `nic::make_machine` | An argument, so the library `checks` needs neither firmware nor device model. A test may pass a stand-in of its own |
| `scheduler`, `observer` | Yours, both may be left out. They get each call after the checks. The stimulus of a scheduler is the judged card, so its calls are judged too. Never call the card behind it |
| `suite()` | The state for weights: `suite().timeline().host.command()` is the command in the slot, `.host.model().settings()` the settings that hold, `.device.table_is_idle()` whether an old generation is held, `.device.events()` the pending events |
| `suite().time().limit_lost_events(true)` | Also judges the 15 ms after a lost event. Only for a schedule in which the CPU can become idle and the lost level does not change back |
| `finish()` | Closes the record. Every violation, the earliest first, each with check, rule, entry, field, expected and actual value. Call it once |
| `first_difference` in [record_check.hpp](record_check.hpp) | Compares two records entry by entry |

Every check follows the record in one pass and keeps nothing per step except violations,
and the list of the [journal](journal.hpp). `suite().journal().keep_passes(false)`
switches that list off for a long run.

One machine exists at a time, because the firmware has one state structure.

## End of an episode

Stop new work, switch a held generation off, wait for the end of every frame, and run on
for 25 ms. Then `unfinished()` is empty. Otherwise it names what is open: a frame, a
command, an old generation or an event. An episode that ends with something open is an
ERROR.

A violation of `CHK-HARNESS` is a mistake of the test bench and no verdict: ERROR too.
Any other violation is a finding.

## Counts

[coverage.hpp](coverage.hpp) counts what the plan asks for. `card.coverage()` has the
counts of one episode, and 0 everywhere if a check failed. `add` sums them up.

| Call | Gives |
| --- | --- |
| `bins()` | The 39 bins of X-01 and the 10 of X-03, each with its name, such as `X-01 VLAN_ADD, wrong length`. All names exist from the start |
| `activity()` | Accepted and rejected commands, drops with LENGTH, LINK, MODE and VLAN, and frames that select a queue pair |
| `empty_bins()` | The bins with count 0 |
| `below_minimum()` | The activity below the [minimum](../../docs/verification/plan.md#random-host) of the qualification set |

A command counts in a bin of X-01 other than OK only if that fault is its only one. A
command with two faults is judged and counts as rejected. To choose bytes and to know
the faults in advance, use `judge` of [command.hpp](../reference/command.hpp).

## Limits of the calls

A call outside its limits judges nothing. `CHK-HARNESS` rejects it with the rule
`stimulus`, and `CHK-REG` rejects a level that cannot exist.

| Call | Limit |
| --- | --- |
| `post_command` | 2 bytes or more, also above 4,096. Only while `host.command()` is empty |
| `set_driver_ok` | Once after each power-on. A subset of the offered features with VERSION_1, CTRL_VQ and MQ |
| `receive` | 0 to 65,535 bytes, not in the past, classification 0 to 200 µs in the primary and 0 to 4 µs in the small profile |
| `set_link` | Down, or up with 1,000,000 kbit/s or more |
| `hold_old_generation` | On only between passes. That is outside of every transaction |
| `lose_next` | Any event except TIMER, whose loss ends in a CPU restart |
| `raise_event`, `raise_queue`, `read_config` | At any time |
