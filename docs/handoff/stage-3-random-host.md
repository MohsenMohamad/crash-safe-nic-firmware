# Stage 3: random host and explorer

Extend the random host to the queues, and write the explorer of the small profile. Read the
[common rules](README.md) first. You act and judge nothing, as in [stage
2](stage-2-random-host.md).

## Scope

| When | Work |
| --- | --- |
| With part 2, next to the firmware and the device model | Rings, doorbells, received and sent frames with a buffer, damaged rings, enable, disable, reset, latencies and stuck operations. The illegal shares and weights of the [plan](../verification/plan.md#random-host) |
| With part 3 | Coalescing. The [explorer](../verification/plan.md#exhaustive-small-profile) in `host/explore` with E1, then E2 and E3. `--capture` for `replay` |

## Deliver

1. The new operations, with a new version of the replay file. A file of stage 2 is still read.
2. Guest memory, rings and buffers of the host as a driver keeps them: free descriptors, chains that are out, used ring read with the 16-bit index. The host fills every buffer with a pattern before it offers it.
3. Shrinking for the new operations. A decision about a latency belongs to the number of a chain and to a step.
4. The explorer as a program: run, limits, report with states, transitions, depth and exclusions. E1 is built and measured before E2 and E3. The first violation gives a path that `replay` can repeat.
5. The comparison of states with equal keys that the plan asks for.
6. In part 2 the field `guest` after `value` in `registers.jsonl`. The names of the new kinds are there since part 1.

## Exact behavior

| Point | Rule |
| --- | --- |
| Legal driver | A chain that is out is not changed. A descriptor is offered again only after it came back in the used ring, or after a reset. `avail.flags` may change at any time |
| Damaged ring | One fault for each damage, of the causes 1 to 7. The host remembers it, because the queue stays in ERROR until a stop or a reset |
| Latencies | 1 to 200 µs in the primary and 1 to 4 µs in the small profile. At most one operation is stuck at a time |
| Host writes at one time | They come before the completions of this time |
| Shutdown | Release every stuck operation or wait for FORCE. Then the conditions of the plan hold |
| Minimums | From part 2 on also the resets, the forced stops and the drop reasons QUEUE, NO_BUFFER, RING_ERROR, BUFFER_SIZE and DISCARD. From part 3 on the notifications at HALTED. Restarts of the CPU come in stage 4 |
| End of the exploration | Complete, violation, or ERROR at a limit. A limit is never a pass |

## Stop and ask

If E1 does not end within 30 minutes on 4 cores or 8 GiB. The reductions are then changed in
the plan before E2 is built. Also if a legal driver cannot reach a bin.

## Checked by

`gcc`, `clang` and `sanitize` for your own tests, with small faulty stand-ins. READY names
seeds, steps, bins, run time, and for each run of the explorer its states, transitions and
depth.
