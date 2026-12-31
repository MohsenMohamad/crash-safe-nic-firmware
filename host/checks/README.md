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
| `Judgement` | `stage`: the lower one of the stages that firmware and device model have, from the CMake property `NIC_STAGE`. `part`: the same for the parts of stage 3, from `NIC_PART`, 0 without it. `card_part`: that of the device model alone, from `model` and `machine`. The rules of coalescing go by it. 0 means the same as `part`. `left_out` stays empty |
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

## Rings

From part 1 of stage 3 on, the checks follow each chain through guest memory. They read the
rings and buffers there when the card looks at them, and compare the bytes when it writes.

- The test owns the memory. It may change a buffer while the driver owns it, and a ring by the rules of virtio.
- The timing and the wire of `PowerOn` stay those of the test. The checks listen in between.
- Commands go through the control queue. `post_command` is for a card without rings.
- `peek` is compared by itself, after each call and around each access.
- `follow_guest_clock()` says that a guest clock drives the card. From then on each step is judged by BEH-05.
- `unfinished()` counts the chains in flight, too. A chain that waits for tokens is not in flight.

From part 2 on they also follow the life of a queue. Every command to a queue is compared with
the table of the [reconciler](../../docs/spec/firmware.md#queue-reconciler), and every 20 ms
deadline is judged from both sides.

- `allow_slow_dma()` permits operations that take longer than the limit or never end.
- A run that ends with a shutdown calls `expect_shutdown()` before `finish`. CHK-DRAIN then asks for every chain that the queues have fetched. Before it, stop new work, restore the normal DMA latency and run on for 100 ms.

From part 3 on the coalescing settings count, and CHK-NOTIFY judges each read of `avail.flags`
by the number and the time of the used chains. Before part 3 a queue with coalescing on is not
judged. The firmware has no share in these rules, so here the part is `card_part`: the device
model is merged first. The bins of X-09 come only when both have part 3.

- `expire_coalescing(queue)` makes the timer of a queue due now. It does nothing if none runs.
- `unfinished()` also counts the used chains that wait for a notification. They end with their timer, so make the timers due or run on.

## Exploration

The [explorer](../../docs/verification/plan.md#exhaustive-small-profile) saves and restores
states and changes times in the firmware, so the checks above cannot follow it. It asks
two smaller judges. The expected results are in
[stage-3.md](../../docs/verification/stage-3.md#what-the-exploration-asks).

[invariants.hpp](invariants.hpp) judges INV-1 and INV-2 along one path. It is a value.

| When | Call |
| --- | --- |
| Power-on | `Invariants rules{profile}` |
| Every entry of the record, in its order | `rules.observe(entry)` |
| Behind an access that made `wants_bank()` true, in `Scheduler::after` | `rules.show_bank(card)` |
| The driver offers a command | `rules.offer_command(bytes, features)` |
| `save` and `restore` of the machine | Copy `rules`, and assign the copy |
| After each pass | `rules.broken()`: the first broken invariant |
| At the end of a path | `rules.finish(card.now_ns())`, then `broken()` again |

`rules.key()` has what the later verdicts depend on. It is a part of the key of a state. Copies
share a list of the settings that they have seen, so numbers in the keys of one run can be
compared, and one run stays in one thread. The invariant `HARNESS` is a mistake of the caller
and no verdict.

[reachability.hpp](reachability.hpp) judges INV-3 when all states are known.

- `add` takes a new state: `Invariants::is_as_wanted(card, profile)`, `rules.command_waits(card)` and the open duties.
- `connect` takes a step from one state to another. A change by the host and an injected loss of an event are no steps, although the explorer follows them.
- A *duty* is something that happens at some time without the host, as long as it stays open: a pass while an event is pending, the end of a running deadline, the end of an operation. Give each one a bit, the same in every state. `done` names the duties that a step does. Without them a card that waits for ever would look like a mistake.
- `trap()` gives nothing if INV-3 holds. Otherwise it gives a state without a way to the goal, or a cycle that the card need not leave.

A command waits only while its queue can serve it: DRIVER_OK and its enable are set, no reset is
requested and it is not in ERROR.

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

[queue_coverage.hpp](queue_coverage.hpp) does the same for queues, with `bins()`, `empty_bins()`
and `add` of `card.queue_coverage()`: the 266 bins of X-02, X-04 to X-08 and X-14 that need no
CPU restart, and from part 3 on the 8 of X-09. A sum over episodes starts as
`QueueCoverage{pairs, part}`.

A command counts in a bin of X-01 other than OK only if that fault is its only one. A
command with two faults is judged and counts as rejected. To choose bytes and to know
the faults in advance, use `judge` of [command.hpp](../reference/command.hpp).

## Limits of the calls

A call outside its limits judges nothing. `CHK-HARNESS` rejects it with the rule
`stimulus`, and `CHK-REG` rejects a level that cannot exist.

| Call | Limit |
| --- | --- |
| `post_command` | 2 bytes or more, also above 4,096. Only while `host.command()` is empty |
| `set_driver_ok` | Once after each power-on, and once after each reset. A subset of the offered features with VERSION_1, CTRL_VQ and MQ |
| `receive` | 0 to 65,535 bytes, not in the past, classification 0 to 200 µs in the primary and 0 to 4 µs in the small profile |
| `set_link` | Down, or up with 1,000,000 kbit/s or more |
| `hold_old_generation` | On only between passes. That is outside of every transaction |
| `lose_next` | Any event except TIMER, whose loss ends in a CPU restart |
| `raise_event`, `raise_queue`, `read_config` | At any time |
| `set_memory` | Regions with bytes that do not overlap |
| `set_ring` | A queue in DISABLED, or from part 2 on in HALTED, that the host has not enabled. A size that is a power of two, up to 256 in the primary and 8 in the small profile. Aligned to 16, 2 and 4, and each ring in one region |
| `set_host_enable`, `set_driver_ok` | Each enabled queue has its rings before DRIVER_OK |
| `ring_doorbell` | Any queue that exists, in every state |
| `expire_coalescing` | Any queue that exists, in every state |
| `finish_dma` | An operation that has started and has not ended, also behind FORCE |
