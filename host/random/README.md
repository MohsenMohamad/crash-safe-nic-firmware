# Random host

Drives a card with long random sequences of legal and illegal operations, after the
[plan](../../docs/verification/plan.md#random-host). The [checks](../checks/README.md)
judge every step. This directory decides what is sent, and never what is right.

## Run it

```sh
build/gcc/host/random/random_host run                       # change set, both profiles
build/gcc/host/random/random_host run --profile small --seeds 17,31 --steps 5000
build/gcc/host/random/random_host run --set qualification --output build/qualification
build/gcc/host/random/random_host replay build/random-host/small-31/shrunk.jsonl
```

| Option of `run` | Meaning | Default |
| --- | --- | --- |
| `--profile` | `primary`, `small` or `both` | `both` |
| `--set` | `change`, `qualification` or `stress`, with the steps of the plan | `change` |
| `--seeds` | Numbers instead of a set | |
| `--steps` | For each seed and profile, behind `--set` or alone | 20,000 |
| `--jobs` | Seeds at one time | One for each CPU |
| `--time-limit` | Seconds for one whole seed | 300 |
| `--shrink-runs` | Episodes to try at most to make a failure smaller | 2,000 |
| `--output` | Directory of the replay files | `build/random-host` |
| `--record` | Also write a replay file of every whole seed | Off |

| Option of `replay` | Meaning |
| --- | --- |
| `--profile` | Refuse a file of another profile |
| `--other-program` | Run a file of another source. Its record is not compared |
| `--save` | Directory for the record of the last episode, see [Saved run](#saved-run) |
| `--capture` | File for the frames at the cable in the last episode, as a [packet capture](../../docs/automation.md#packet-capture). It is there also if the run fails or crashes |
| `--time-limit` | As above |

The last line is the result, and the exit code says the same.

| Result | Code | When |
| --- | ---: | --- |
| PASS | 0 | Every seed ran to its end, no check failed, and all counts reach the plan |
| FAIL | 1 | A check failed, a process crashed, or a step took longer than 10 s. `replay` gives it also for a failure that was expected |
| ERROR | 2 | No verdict: an empty bin, too little activity, no step, an episode with something open, a mistake or an exception of the test bench, the time limit of a whole seed, a damaged replay file, or one for a card that has more |
| NOT_RUN | 2 | Firmware or device model are not there for stage 2 |

A single seed has too few drops for the minimums, so it ends with ERROR. Its own line
still says PASS if no check failed. A failure ends its seed early, so missing counts say
nothing in that run and the result is FAIL. An ERROR of another seed does not change that.

The minimums are those of the qualification set. On a card [with queues](#queues), a
smaller set needs the same share of commands, resets, forced stops and drops as it has of
the 4,000,000 steps, and at least one of each. With [coalescing](#coalescing) this holds
for the 100 notifications at HALTED too. The bins of the queues count only from 4,000,000
steps on. 25 bins need a wrong firmware and are left out: an illegal command that
no race can explain.

The deadlines come from [docs/automation.md](../../docs/automation.md#timeouts-and-hangs),
and `NICT_TIME_SCALE` scales both. Nobody can tell from outside whether the card or the
test bench is to blame for a crash. So every crash is a FAIL, also an exception that leaves
the card.

## How a run works

| Part | Task |
| --- | --- |
| [random.hpp](random.hpp) | The only source of chance, with a published algorithm |
| [generator.hpp](generator.hpp) | Traits of a seed, beginning of an episode, next operation by weights |
| [commands.hpp](commands.hpp), [frames.hpp](frames.hpp) | Bytes for a command with one chosen fault, and for a frame with one aim |
| [driver.hpp](driver.hpp) | What a legal driver keeps in guest memory: rings, buffers, chains that are out, the damage of a ring. Also the latency of each DMA operation |
| [player.hpp](player.hpp) | Runs an episode on a judged card and applies the schedule |
| [replay.hpp](replay.hpp), [shrink.hpp](shrink.hpp) | Replay files, and smaller episodes with the same failure |
| [recording.hpp](recording.hpp), [wire_tap.hpp](wire_tap.hpp) | The files of a saved run, and the packet capture |
| [campaign.hpp](campaign.hpp), [workers.hpp](workers.hpp) | A whole seed, and one process for each |
| [fuzz.hpp](fuzz.hpp) | Command sequences for libFuzzer |

- **One process for each seed.** The firmware has one state structure, and a crash or an
  endless loop then ends one seed only. Seed 17 runs twice, the second time in a newly
  started program with another address layout. Both records must be equal.
- **Seeds are shifted.** Eight seeds are few for rare traits. A constant is added to each
  seed, so that the change set has every illegal share, a start near a wrap, and each
  family in six seeds or more, and the one seed of the stress set has every family.
- **No question to the reference model.** A command has the chosen fault by the way it is
  built. If the reference model sees it differently, the command is sent all the same and
  the checks report it. The settings that the model expects only guide what is likely, and
  some frames do not look at them.
- **Each limit has its turn.** A list has every way to break one rule alone and just barely:
  one byte short or long, the first number that is too large, one count that wraps. Nine of
  ten planned illegal commands take the one that the seed has used least.
- **Decisions belong to operations.** An operation acts between two passes, or before or
  after the access with a number that counts from its start. So a decision stays the same
  if another operation is removed.
- **One command at a time.** A command waits for an empty slot. If an old generation is
  held then, it is released first.
- **What a driver cannot do does nothing.** A reset during a reset, a chain without free
  descriptors, or the end of a DMA operation that is over has no effect. So an episode stays
  legal when operations are removed from it.
- **Same failure.** Two failures are the same if check, rule and field are equal. Decimal
  numbers and hashes in the field are left out, because they count frames and passes.

## Queues

Queues that stop, reset and recover need part 2 of stage 3 in firmware, device model and
machine. [real_card.hpp](real_card.hpp) reads the property `NIC_PART` of the three targets.
Below part 2 a run is the one of stage 2, with the same operations and the same hashes.
With part 2 a run has these operations too, and nothing has to be switched on by hand.

| Point | How it is done |
| --- | --- |
| Rings | Equal in length for all queues of an episode, 4 to 256 entries, 4 or 8 in the small profile. The first index is near the wrap in the seeds that begin near one |
| Descriptors | Each has a buffer of 2,048 bytes, filled with a pattern. It is free again when its chain is in the used ring, whatever the length there says |
| Damage | The last chain of an offer gets one fault, which the operation names by its cause. The ring gets nothing more until it is repaired at rest, or until a reset |
| Start | New rings at the same guest addresses. The old ones stay as they were, so a late access to them is seen |
| Latencies | A function of the seed, the number of the chain and the step. One operation at most is stuck, until it is ended by hand or the shutdown |
| Rare orders | Some operations are aimed at the first accesses of a pass near a deadline, a stop or a reset, because the plan asks for these races |
| Shutdown | All TX queues are disabled. Half of the stuck operations are ended, the others wait for FORCE. If the device model has part 3, every coalescing timer is due at the end |

## Coalescing

One notification for several chains needs part 3 of stage 3 in the same three targets.
Below part 3 every run has the same operations and hashes as before.

| Point | How it is done |
| --- | --- |
| Settings | Six of ten legal coalescing commands collect 2 to 5 chains, for a time from 1 µs to 60 ms, so that it can end in every state of a queue. The others have any values |
| Expired timers | A new operation makes the timer of a queue due now, inside a pass too |
| Rare meetings | The time of a notification meets the last chain that it needs at one moment: in RUN the timer is ended then, in STOPPING the DMA operation. And a queue with a stuck operation is stopped while its timer runs |

## Replay file

One JSON object per line, without spaces, in this order. The program accepts only lines
that it would write itself.

| Line | Fields |
| --- | --- |
| Header | `replay`: format version, 3 on a card with [coalescing](#coalescing), 2 on one with [queues](#queues) and otherwise 1. `commit`, with a `+` if the source had local changes. `build`: build ID. `profile`. `seed` |
| Episode | `features`: 16 hexadecimal digits. `time_us`, `tbl_gen`, `cc_seq`: the first values. From version 2 on also `ring_entries`, `ring_base`: the first index, and `latencies`: a number that gives all of them, 0 for 1 µs each |
| Operation | `id`. `run_ns`: how long the card runs then. `before_access` or `after_access`, if it acts inside a pass. `op` and its values |
| End of an episode | `steps`. `hash`: final state hash |
| Ending | `end`: `pass`, `fail`, `error` or `crash`. `check`, `rule`, `field` of a failure. `sum`: checksum of all lines above |

| `op` | Values |
| --- | --- |
| `command` | `size`, `bytes`. Version 1 only |
| `frame` | `delay_ns` until its arrival, `classify_ns`, `size`, `bytes` |
| `link` | `up`, `rate_kbit` |
| `raise`, `lose` | `event` |
| `raise_queue` | `queue` |
| `hold` | `on` |
| `config`, `wait` | None |

These need version 2 or 3:

| `op` | Values |
| --- | --- |
| `offer` | `queue`. `copies` of the chain. `cause`: 0, or the [cause](../../docs/spec/host-interface.md#rings) that the last one deserves. `variant`: which descriptor is damaged, and how. `kick`: the doorbell follows. `pieces`: one word for each descriptor, `r` or `w` and its size. `size`, `bytes`: what the device reads first |
| `doorbell` | `queue` |
| `quiet` | `queue`, `on`: bit 0 of `avail.flags` |
| `enable` | `queue`, `on`. `repair`: undo the damage first |
| `reset` | None |
| `start` | `negotiated`: feature bits. `left_off`: one bit for each queue that stays disabled |
| `stick`, `finish` | `chain`: its number in the episode. `step`: 0 to 3 as in [observation.hpp](../../interface/observation.hpp) |
| `expire` | `queue`: its coalescing timer is due now. Version 3 only |

`bytes` leaves out zeros at the end, and `size` counts them. The final state hash covers
every entry of the record and the active settings at the end. A FNV-1a checksum shows
damage. It does not protect against a person, so all values are checked too.

The same commit gives the same operations and hashes with every compiler. Only `build`
differs. A file of another commit is refused, because its record cannot be promised.
Files of an older version stay readable, also on a card that has more.
After a crash or an expired step, the file ends with the operation in which it happened,
and with `crash`.

## Saved run

`replay --save` writes two files, also if the run fails or crashes.

| File | Content |
| --- | --- |
| `registers.jsonl` | One line for each entry of [observation.hpp](../../interface/observation.hpp), with the fields `number`, `time_ns`, `kind`, `address`, `value` and `guest`. The last line has the kind `closed`. Without it the file is not complete |
| `firmware.bin` | The 8 KiB of [retained RAM](../../docs/spec/management.md#retained-ram-layout), as far as the accesses show it. A word that nobody has read or written since the power-on is 0 |

## Fuzzing

`fuzz_commands` judges any input as a sequence of commands. Without libFuzzer it runs the
inputs of files. With it, only this target can be linked:

```sh
cmake --preset clang -B build/fuzz -D RANDOM_FUZZER=ON
ninja -C build/fuzz fuzz_commands
build/fuzz/host/random/fuzz_commands -max_len=512 build/corpus
```

At a failure it prints a replay file for `random_host` and ends.

## Tests

`tests/` has a small card and firmware of its own, the stand-in, which can be given one of
several flaws. It borrows classifier and commands from the reference model, so it says
nothing about them. `random_rehearsal FLAW run ...` is the command above with that card, and
`random_rehearsal queues/FLAW run ...` the same with queues. `coalescing/FLAW` stands for a
card of part 3. `random_rehearsal coalescing/none` shows such a run before the real card has
it.
