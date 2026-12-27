# Stage 3: frozen expectations

Literal stimuli and expected entries for the rows of [stage
3](../handoff/stage-3-verification.md#scope), worked out from the
[specification](../spec/README.md) before the firmware and the device model of this stage
existed. The rows themselves are in [witnesses](witnesses.md) and
[detectors](detectors.md). A later change of a value names its cause and a rule. The
notation and the values of [stage 1](stage-1.md) and [stage 2](stage-2.md) hold here too.

This page has part 1, the first working queue. Parts 2 and 3 follow with their rows. The
target property `NIC_PART` of firmware, device model and adapter decides which rows run. A
row of a part that one of them does not have is `NOT_RUN`.

## Limits of the stimuli

A stimulus outside these limits is a mistake of the test. CHK-HARNESS rejects it with the
rule `stimulus`, and self-tests hold every frozen stimulus against the limits. The content
of a ring has no limits, because the device treats it as untrusted.

| Stimulus | Limit | From | Used here |
| --- | --- | --- | --- |
| `set_memory` | Regions that do not overlap and do not pass 2^64. The bytes stay valid until the last chain that was fetched with them has ended | VHU-10 | One to three regions |
| `set_ring` | Queue DISABLED and not host-enabled. Size a power of two, at most 256, small 8. Each ring in one region. Alignment 16 for descriptors, 2 for the available ring, 4 for the used ring | `interface/testbench.hpp`, virtio 1.3 | Size 256, small 8. Any base |
| `set_host_enable` | A queue that is host-enabled while DRIVER_OK is set has its rings | VHU-03, VHU-06 | Once for each queue |
| `set_driver_ok` | As in stage 2 | HIF-01, HIF-03 | All features |
| `ring_doorbell` | An existing queue, in every state | QUE-03 | TX, RX and control queue |
| DMA latency | 1 to 200 µs, small 1 to 4 µs. Asked once when the operation starts | [Parameters](../spec/behavior.md#parameters) | 1, 4 and 200 µs |
| Used ring | Written by the device only. Before START the driver may put any index there | [Queue states](../spec/device-interface.md#queue-states) | Index 0, 500, 65,530, 65,534, 65,535 |
| Buffers | The driver leaves the buffers of a chain alone until its used index is visible | Virtio 1.3 | |
| `avail.flags` | 0 or 1 at any time | RNG-03 | Both |
| `Device::write`, Q_RATE and Q_BURST | Any value | [Queue registers](../spec/device-interface.md#queue-registers) | 0, 9,765, 10,000,000. 3,036, 6,072, 1,250,000 |
| `PowerOn.tbl_gen` | Any value | [Settings bank](../spec/device-interface.md#settings-bank) | 5, `0xFFFFFFFE` |
| Monotonic clock of the guest clock | Never goes back | BEH-05 | Jumps of 0.5 ms, 50 ms and 1 s |

`post_command` is not used with rings, because the control queue fills the slot.

## Guest memory

One region from `0x0` to `0x67FFFF`, unless a row differs. Virtqueue `q` has:

| Part | Address | Size |
| --- | --- | ---: |
| Descriptors | `0x100000` + `0x4000` · `q` | 4,096 |
| Available ring | `0x101000` + `0x4000` · `q` | 518 |
| Used ring | `0x102000` + `0x4000` · `q` | 2,054 |
| Buffer `i` | `0x200000` + `0x80000` · `q` + `0x800` · `i` | 2,048 |
| Free for the rows | `0x0` to `0xFFFFF` | |

Chain `i` has head `i` and one descriptor, which points to buffer `i`. An RX chain has 1,530
writable bytes `ff`. A TX chain has 12 bytes `00` and a frame. Buffer 2,048 and more bytes:
the row names the address. A ring entry of `avail` at index `x` is in slot `x` mod 256.

| Item | Bytes |
| --- | --- |
| Frame Z(`n`, `i`) | `02 4e 49 43 00 01`, `02 00 00 00 00` and `i`, `88 b5`, then byte `k` = `k` mod 256 for `k` from 14 to `n` − 1. A shorter frame is cut |
| Header of a received frame | `00 00 00 00 00 00 00 00 00 00 01 00` |
| Used element of head `h`, length `l` | `h` in 4 bytes, `l` in 4 bytes. Head 255 and length 0: `ff 00 00 00 00 00 00 00` |
| Flags of a descriptor | 1 NEXT, 2 device-writable, 4 INDIRECT |

CRC-32 of Z(`n`, 0): 13 bytes `0xD6A4164B`, 14 bytes `0x88D19480`, 60 bytes `0x1F6601F4`,
64 bytes `0xF6C0F295`, 1,518 bytes `0x210B01B2`, 1,519 bytes `0xB0FEF953`, 5,000 bytes
`0xAFB9457C`. Z has no hash type, so with one queue pair and without RSS it selects
virtqueue 0.

*Start S3*: the card of stage 2 at `S` + 1 ms, idle. At one time come `set_memory`, the
rings of all queues, 256 chains in each RX ring, every host-enable, then DRIVER_OK with all
features. The row begins when the CPU waits again. In an *L2* row the test plays the CPU:
the same calls, Q_RATE and Q_BURST of the row, then START := 1 in Q_CMD of the queue.

## Values

| Item | Value | From |
| --- | --- | --- |
| Floor of a TX queue | 9,765, small 976 | 10,000,000 / 1,024 = 9,765.6, 1,000,000 / 1,024 = 976.6 |
| Wire time, 10,000,000 kbit/s | 14 bytes 12 ns, 60: 48, 64: 52, 1,518: 1,215 | 0.8 · `n`, rounded up |
| Wire time, 1,000,000 kbit/s | 14 bytes 112 ns, 60: 480, 1,518: 12,144 | 8 · `n` |
| Tokens of a frame of 1,518 bytes at 9,765 | 1,243,626 ns | 12,144,000,000 / 9,765 = 1,243,625.2 |
| Tokens of two | 2,487,251 ns | 24,288,000,000 / 9,765 = 2,487,250.4 |
| Pending count | (`avail_idx` − next index) mod 65,536 | RNG-01: (255 − 65,535) mod 65,536 = 256 |
| Trace record 3, START of queue `q` | `0x00010003` + `q` · 256 | Queue 1: `0x00010103` |
| Trace record 6 | `0x0000FF06` | |
| `frame_end` | Virtqueue, QUEUE `0x106`, NO_BUFFER `0x107`, BUFFER_SIZE `0x108`, RING_ERROR `0x10A` | `DROP_BASE` + number of the counter |

## One chain

Every row with a chain shows this. Times are in ns from the moment at which the queue
looks at the ring. `d`, `s`, `e` and `x` are the latencies of data, status, element and
index, 1,000 unless a row differs. `w` is the wire time.

| Step | RX | TX | Control |
| --- | --- | --- | --- |
| Look | `available_index`, then `fetch` of each chain | Same | Same |
| Data | `guest_write` of header and frame at `d` | Frame read at `d`, `frame_sent` at `d` + `w` | Slot full at `d` |
| Return starts at `r` | `d` | `d` + `w`. TX_LENGTH: 0. TX_LINK: `d` | CC_DONE + `s` |
| Element | Visible at `r` + `e`, not before anything that the queue returned earlier | | |
| Index | Visible at `r` + max(`e`, `x`), not before the same | | |
| Behind the index, at the same time | `available_flags`. `notify` if bit 0 is 0 | Same | Same |
| Length in the element | Bytes written: 12 + `n`. BUFFER_SIZE: 0 | 0 | 1 |

`r` of a chain is not before `r` of the chain that its queue fetched before it. Each part of
a chain that ends sets nothing else: no register of the queue raises its bit except Q_STATE.

## Rings

| Row | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- |
| W-RNG-01 | Queue 1, base and used index 65,535, `avail_idx` 255 before START, slot `x` holds head `x`, frames Z(14, `x`) | 256 `fetch`, heads 255, 0, 1, … 254. The 256th comes 448,951 ns after START: (256 · 112,000,000 − 24,288,000,000) / 9,765. Used index 255. Counter 11 and 12: 256, Q_BYTES 3,584. RUN, Q_ERR 0 | `avail_idx` 256: ERROR at START, Q_ERR 1, no `fetch`, used index 65,535 |
| W-RNG-02 | Queue 1 and, in another run, queue 8 (small: 4), base 0. Then `avail_idx` := 257 (small: 9) and a doorbell | ERROR at the doorbell, Q_ERR 1, no `fetch`, used index 0 | `avail_idx` 256 (small: 8), Z(14, `i`) or the command `02 00 05 00`: all served |
| W-RNG-03 | Queue 1, base and used index 65,535, one chain with head 255 | `guest_write` of `ff 00 00 00 00 00 00 00` at `0x106000` + 4 + 8 · 255 = `0x1067FC`, then of `00 00` at `0x106002` | 65,534: slot 254, `0x1067F4`, then `ff ff` |
| W-RNG-04 | Queue 1, Z(60, 0), element 200,000, index 1,000 | Element and index at 1,000 + 48 + 200,000 = 201,048, in this order | Queue 3 with a doorbell at the same time and 1,000 for all: frame left at 1,096, returned at 2,096. Queue 1 as before |
| W-RNG-05 | Queue 1, Z(60, 0). The host sets `avail.flags` = 1 `[used_index → available_flags]` | `available_flags` 1, no `notify`. `used.flags` 0 | `[available_flags → notify]`: `available_flags` 0, one `notify` |
| W-RNG-06 | Queue 0, Z(64, 0) | Length 76. Buffer 0: header, frame, then `ff` from byte 76 to 1,529 | Four descriptors of 1, 11, 5 and 1,513 bytes at `0x10000`, `0x11000`, `0x12000`, `0x13000`: the same bytes and length |
| W-RNG-07 | Queue 0, first chain with 75 bytes, Z(64, 0) | No `guest_write` in the buffer. Length 0. Returned 1,000 after the look. Counter 8: 1, counter 1: 0. Q_BYTES 0 | 76 bytes: length 76, counter 1: 1, Q_BYTES 64 |
| W-RNG-08 | Queue 1. (a) Slot 0 holds 256. (b) Head 0, NEXT, `next` = 256 | ERROR, Q_ERR 2, no `fetch` | Head 255. Head 0, NEXT, `next` = 255: sent |
| W-RNG-09 | Queue 1. Descriptors 0 and 1 of 13 bytes, NEXT in both, 0 → 1 → 0 | ERROR, Q_ERR 3. BOOT_COUNT stays | Descriptors 0 → 1 → … → 255, the first 26 of 1 byte, the others of 0: one frame Z(14, 0) |
| W-RNG-10 | One region `0x0` to `0x0FFFFFFF`. Queue 1: 26 bytes with Z(14, 0), then `0x0FFFFFF0` with 17 bytes | ERROR, Q_ERR 4 | 16 bytes: a frame of 30 bytes |
| W-RNG-11 | Queue 0, first chain: `0xFFFFFFFFFFFFFFF0`, 32 writable bytes. Z(14, 0) | ERROR, Q_ERR 4, `frame_end` `0x10A`. Bytes `0x0` to `0x1F` unchanged | `0x0`, 32 bytes: length 26 |
| W-RNG-12 | Regions `0x0` to `0xFFFF`, `0x10000` to `0x1FFFF`, `0x100000` to `0x67FFFF`, apart in the memory of the test. Queue 1: 26 bytes with Z(14, 0), then `0xFFF0` with 32 bytes | ERROR, Q_ERR 4 | `0xFFF0` with 16 and `0x10000` with 16 bytes: a frame of 46 bytes |
| W-RNG-13 | Queue 1. Descriptor 0 with INDIRECT, 32 readable bytes at `0x10000`. They hold a legal table: 26 bytes with Z(14, 0), and an unused entry | ERROR, Q_ERR 5 | No INDIRECT: a frame of 20 bytes |
| W-RNG-14 | Queue 1: 26 readable, 1 writable, 1 readable | ERROR, Q_ERR 6 | 26 readable, 1 readable, 1 writable: a frame of 15 bytes, length 0 |
| W-RNG-15 | Queue 1: 11 readable bytes | ERROR, Q_ERR 7 | 12: `fetch`, counter 13: 1, length 0, returned 1,000 after the look |
| W-RNG-16 | Queue 8, one run each: 1 readable and 1 writable. 2 readable and 0 writable | ERROR, Q_ERR 7, CC_STATE 0, no CTRL event | `03 00` and 1 writable: status byte `01`, length 1 |
| W-RNG-17 | Queue 0, first chain with one writable descriptor of 0 bytes. Z(14, 0) | ERROR, Q_ERR 7, `frame_end` `0x10A` | 1 byte: `0x108`, returned with length 0 |
| W-RNG-18 | Queue 1, one run each. (a) Descriptor 0 INDIRECT and NEXT to 1, descriptor 1 NEXT with `next` 256. (b) Descriptor 0 INDIRECT and NEXT with `next` 256. (c) 5, 5 and 1 readable bytes, INDIRECT in the third. (d) `avail_idx` 257, slot 0 holds 256. (e) Descriptor 0 NEXT with `next` 256, 16 bytes at `0xFFFFFFFFFFFFFFF0` | Q_ERR 5, 2, 5, 1, 2 | (a) without INDIRECT: 2. (e) with `next` 1: 4 |
| W-RNG-19 | Queue 1, 200,000 for every operation, five chains Z(60, `i`), slot 3 holds 256. One doorbell. 500,000 later slot 3 := 3 and a doorbell | `fetch` of 0, 1, 2, then ERROR at the same time, Q_ERR 2. Frames left at 200,048, 200,096, 200,144. Used index 1, 2, 3 at 400,048, 400,096, 400,144. Nothing afterwards | Slot 3 holds 3: used index 5 |
| W-RNG-20 | Queue 1: Z(13), Z(14), Z(1,518), Z(1,519) | Frames left at 1,012 and 2,227. Returned at 1,000, 2,012, 3,227, 3,227. Counters 11: 4, 12: 2, 13: 2, 14: 0. Q_BYTES 1,532. Lengths 0 | Link down: returned at 1,000, 2,000, 2,000, 2,000. Counters 12: 0, 13: 2, 14: 2. Q_BYTES 1,532 |
| W-RNG-21, L2 | Queue 1, rate 9,765, burst 3,036. Before START: Z(1,518, 0), Z(1,518, 1), 5,012 readable bytes at `0x2C0000`, Z(1,518, 3) | From START: `fetch` of 0, 1, 2 at 0. Frames left at 2,215 and 3,430. Returned at 3,215, 4,430, 4,430. Chain 3: `fetch` at 1,243,626, left at 1,245,841, returned at 1,246,841. Counter 13: 1. Q_BYTES 3,036, then 4,554. Rate 0 in place of 9,765: the same without a `fetch` of chain 3, because START fills the bucket at any rate | Z(1,518) in the third place: `fetch` at 1,243,626. Rate 0: never |
| W-RNG-22 | Start S3 with small steps: 1,000 operations of `mt19937_64` with seed 17, a received Z(14 to 1,518), a TX chain Z(14 to 200) on a random TX queue or a control command, 0 to 5 µs apart. A driver that takes returned chains back | `used.flags` of all nine rings is 0 behind each entry | Queue 3 without a chain: its used ring keeps every byte |
| W-RNG-23, L2 | Queue 1, rate 10,000,000, 9 chains Z(60, `i`), 200,000 for every operation, one doorbell. Small: 1,000,000, 3 chains, 4,000 | 8 `fetch` at 0, Q_INFLIGHT 8. Frame `k` left at 200,000 + 48 · `k`, returned at 400,000 + 48 · `k`. The ninth `fetch` at 400,048. Small: 2 `fetch`, the third at 4,000 + 480 + 4,000 = 8,480 | |
| W-RNG-23, L3 | Start S3 and nothing else for 1 s | Every RX queue: no `fetch`, Q_INFLIGHT 0, Q_AGE_US 0. No write to a Q_CMD | Queue 8, `02 00 05 00` and `02 00 06 00`: the second `fetch` at the used index of the first |
| W-RNG-24, L2 | Queue 1, rate 9,765, burst 3,036, three chains Z(1,518, `i`) before START. Q_THROTTLED read 1,000 later, cleared, read. Again after the third `fetch` | From START: frames left at 2,215 and 3,430, the third at 1,245,841. Q_THROTTLED 1, 1, then 1, and 0 behind a clear | Two chains: 0 each time |
| W-RNG-25, L2 | Queues 1, 3, 5 and 7, rate 10,000,000, burst 6,072, 4 chains Z(1,518, `i`) each, four doorbells at one time | 16 `fetch` at 0. Frame `k` = 1 … 16 left at 1,000 + 1,215 · `k`, queues 1, 3, 5, 7, 1, … The last one is returned at 21,440 | Queue 5 alone: left at 2,215, 3,430, 4,645, 5,860 |
| W-RNG-26 | Queue 1, base 65,530, used index 65,530, 8 chains Z(14, `i`) in slots 250 to 255, 0, 1 | `fetch` from slot 250 on. Used elements in the same slots, used index 2 | Used index 500, one chain: element in slot 244, index 501 |
| W-RNG-27 | Queue 1: 12 bytes header, `0xFFFFFFFFFFFFFFFF` with 0 bytes, 60 bytes | A frame of 60 bytes | 1 byte: ERROR, Q_ERR 4 |
| W-RNG-28 | Queue 0, `avail_idx` := 257 in Start S3, a doorbell, 1 s, then Z(64, 0) and 10,000 later Z(64, 1) | RUN for 1 s. `frame_end` `0x10A`, ERROR, Q_ERR 1. Then `0x106`. Counters 0: 2, 6: 1, 10: 1 | 256: virtqueue 0 twice |
| W-RNG-29, L2 | Queue 1, rate 9,765, burst 1,250,000 at START, then 3,036. Three chains Z(1,518, `i`), a doorbell | From the doorbell: `fetch` at 0, 0 and 1,243,626 | Burst 1,250,000: three at 0 |
| W-RNG-30 | Queue 8: `02 00 05 00` and 3 writable bytes `ff ff ff` | `00 ff ff`, length 1 | 1 writable byte: `00`, length 1 |
| W-RNG-32 | Queue 1, four chains Z(1,518, `i`) before START. Link down 600,000 after START | From START: `fetch` of the third at 1,243,626. No `frame_sent` for it, returned at 1,245,626, counter 14: 1. `fetch` of the fourth at 2,487,251 | Down at 300,000, up at 900,000: the third is sent |
| W-RNG-34, L2 | Queue 0, Z(64, 0) and Z(64, 1) at one time with classification 0. Element of the first 200,000 | Bytes at 1,000. Used index 1 and 2 at 201,000, nothing in the used ring before. Q_INFLIGHT 2, then 0 | 1,000 for all: both at 2,000 |
| W-RNG-35 | Queue 1, 9 chains Z(60, `i`), slot 8 holds 256, one doorbell | 8 `fetch` at 0. ERROR and Q_ERR 2 at 2,048, the used index of the first. Used index 8 at 2,048 + 7 · 48 = 2,384 | 7 good ones: ERROR at 0, used index 7 |

W-RNG-23 has 3 chains in the small profile, because 9 do not fit in a ring of 8. Two are in
flight, and the third is fetched at the first used index.

Descriptor split of W-CTL-24:

| Form | Readable descriptors | Sum |
| --- | --- | ---: |
| 1 | 309 | 309 |
| 6 | 2, 8, 256, 2, 1, 40 | 309 |
| 255 | 54 of 2 bytes, 201 of 1 byte | 309 |
| Neighbor | The six, a descriptor of 0 bytes behind each | 309 |

## Commands and settings with rings

Commands go through queue 8, with 1 writable byte. Slot full 1,000 after the doorbell. The
status byte is visible 1,000 after CC_DONE, and the index 1,000 after that.

| Row | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- |
| W-CTL-24 | R in each form | Status `00`, the bank of [R](stage-2.md#commands), length 1 | The fourth form: the same |
| W-SET-03 | Data 200,000 in queue 0. Z(60, 0), and `00 00 00` at the same time. Link down 50,000 later | TBL_OLDEST = g until 201,000. The LINK pass before that. Then one CC_DONE `0x00000001` | No frame: CC_DONE in the pass of COMMIT |
| W-SET-04 | Data 200,000 in queue 0. Z(60, `i`) each 5,000 for 1 ms, 200 frames. `00 00 00` at 400,000 | Frames from COMMIT on hold g + 1. CC_DONE after the last frame of g, and within 10 ms of it | No frame |
| W-SET-05 | `04 00 04 00`, R. Data 200,000 in queue 6. F3, then `04 00 02 00` | F3 in virtqueue 6. Status byte after its used index. F3 again: virtqueue 2, `0xAFC7327F` mod 2 = 1 | `04 00 04 00`: F3 again in virtqueue 6, mod 4 = 3 |
| W-SET-06 | As before, then R with all entries 0 | Status byte after the used index of F3. F3 again: virtqueue 0 | `04 00 02 00`, R: PAIRS 2, F3 in virtqueue 6 |
| W-SET-07 | TBL_GEN `0xFFFFFFFE`, `04 00 04 00`. F3 with 200,000 in queue 6, then `04 00 01 00` | F3 holds `0xFFFFFFFF`. TBL_GEN 0, TBL_OLDEST `0xFFFFFFFF`, no CC_DONE until its used index | TBL_GEN 5: 7 and 6 |
| W-SET-15 | Queue 0: Z(13), Z(14), Z(1,518), Z(1,519) | Counters 0: 4, 1: 2, 2: 2. Lengths 26 and 1,530 | Link down: 2: 2, 3: 2, 1: 0 |
| W-SET-16 | Queue 0, slot 0 := 256. Z(64, 0) and Z(64, 1), one run each: (a) 10,000 apart, (b) both 1,000 from now while the CPU waits | `0x10A`, Q_ERR 2, then `0x106`. Counter 0: 2. (b) At 1,000 in this order: start and end of the first frame, the first access of a pass, start and end of the second. The next access at 1,100. The pass reads EV_PENDING as `0x4` | Slot 0 := 255: virtqueue 0 twice. (b) At 1,000 start and end of the classification of the first, then of the second, and no pass |
| W-SET-20 | Data 200,000 in queue 0. For each command Z(60, `i`), then the command at the same time: `00 00 01`, `00 01 01`, MT(1, 2), `01 01` and A, `02 00 05 00` twice, `02 01 05 00`, `04 00 02 00`, R, `06 00` and `06 01` with 8 bytes `00` | Each time TBL_GEN + 1, and CC_DONE with status 0 after the used index of the frame | `02 00 00 10`: status 1 before it, TBL_GEN + 0 |

In W-SET-16 (b) the first frame stops the queue and so raises QUEUE. BEH-01 has the pass
before an arrival, and an event that another one makes due at the same time comes next if
its place in the order has passed. So the wait ends and the first access comes before the
second frame. That one still arrives before the second access, 100 later.

In W-SET-20 every frame to D is accepted, because the first command turns the promiscuous
mode on.

W-SET-07 needs four queue pairs before the frame. That is one COMMIT, so the generation at
power-on is one less than the one that the frame holds.

## Start of a queue, order and time

| Row | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- |
| W-QUE-01 | Start S3 without the enable of queue 1. `avail_idx` 3, no doorbell. Then the enable | In the QUEUE pass: Q_RATE := 9,765 (small: 976) and Q_BURST := 3,036, then Q_CMD := 1. Three `fetch` at the time of Q_CMD | `avail_idx` 0: the same writes, no `fetch` |
| W-RAC-20 | Queue 1 as in W-QUE-01 with one chain. A doorbell 100 ns before the access of START. In another run 100 ns after it | One `fetch`, at START | No doorbell |
| W-VHU-14 | Start S3. Z(64, 0) and one TX chain Z(60, 0) in queue 1 | For each: `available_index`, `fetch`, …, `used_element`, `used_index`, `available_flags`, `notify` | `avail.flags` = 1: the same without `notify` |
| W-VHU-15 | Start S3 on a guest clock at monotonic time 5 s. Polls 1 ms apart, then one 1 s after the last | `follow` returns 900,000,000. TIME_US + 100,000, and the rest of the last pass. No step above 1 ms, ten sweeps, no `cpu_start` | 50 ms: returns 0, TIME_US + 50,000. 0.5 ms: one step |
| W-VHU-17 | A front-end at the socket of `nic_device` with one queue enabled. SET_VRING_CALL with a second descriptor | One signal at the second descriptor within 1 s, none at the first | Queue not enabled: no signal within 100 ms |
| W-VHU-18, L2 | Queue 0. Z(64, 0) with data 200,000. 50,000 later `set_memory` with a copy of all bytes at another place, then Z(64, 1) | Buffer 0, element 0 and index 1 in the old bytes, buffer 1, element 1 and index 2 in the new ones. Both returned at 201,000 | First frame returned before `set_memory` |
| W-GST-07 | [Guest test](#linux) | | |
| W-CPU-21 | After a clear start with HOST_STATUS 1: CPU restart with cause 2, link down (a) at once, (b) in the instant before the LINK pass reads LINK_STATE, (c) as (a) with `lose_next(LINK)` | HOST_STATUS := 0 in the first LINK pass | No change: HOST_STATUS := 1 |
| W-LOP-19 | Clear start with rings as in Start S3, without enables and DRIVER_OK. Two events are lost at one time, with the [change](stage-1.md) of each. 21 pairs | Both served within 15 ms | One lost event |

W-QUE-01 asks for an old Q_BURST of 1,250,000. Only the firmware writes this register, and it
writes 3,036 only. So the row judges the write itself: QRC-04 asks for it before each START,
whatever the register holds.

## Linux

W-GST-07 boots the guest of [stage 0](stage-1.md) with `nic_device` in place of
`fixed_device`.

| Seen at | Expected |
| --- | --- |
| Guest | Driver `virtio_net`, MAC address `02:4e:49:43:00:01`, 100 of 100 answers to `ping -c 100 -i 0.02 -s 1400`, a kernel without a warning |
| Record | Features `0x1020000100CF0020`, 100 echo requests in order, every `control` with status 0, and for each virtqueue at the end `returned` equal to `fetched` ([record](../automation.md#record-of-the-device-process)) |

Such a ping is a frame of 14 + 20 + 8 + 1,400 = 1,442 bytes.

## What stays free

A check that rejects one of these is wrong:

- a TX or control chain that is seen before its doorbell
- the order of queues within a pass, and of the reads within a call
- when the trace record of a command is written within its pass
- entries of one time that belong to different chains, in any order
- `dma_end` in front of or behind the `guest_write` and the other entries of its operation, at the same time
- the pieces of a `guest_write`: one for each descriptor or one for bytes that follow each other
- one `available_index` for several chains, or one for each
- a `pending` or `level` in front of or behind the entry that causes it, at the same time
- one extra pass after every change that the firmware caused itself
- which commands of one pass come first, and whether Q_RATE or Q_BURST is written first
- the points of stages 1 and 2, which still hold

## Defects of part 1

The *entry* is the first one at which the check must fail.

| ID | Test and trigger | Check, rule and entry | Neighbor |
| --- | --- | --- | --- |
| F-58 | W-SET-03, a frame held | CHK-LOOP, LOP-03: fifth read of TBL_OLDEST in a pass | No frame held |
| F-64 | W-RNG-09, the loop | CHK-RESTART, SYS-08: the write to PANIC | W-RNG-08 |
| F-74 | W-SET-04 | CHK-TIME, CCX-04: first entry more than 10 ms after the last frame of g | No frame held |
| F-93 | W-SET-20, `02 00 05 00` | CHK-ACK, CCX-06: CC_DONE while the frame holds g | W-SET-07 |
| M-05 | W-RNG-01 | CHK-RING, RNG-10: Q_ERR 1 for 256 chains | W-RNG-02, 256 chains from base 0 |
| M-07 | W-SET-07. CHK-REG masked | CHK-CLASS, CTL-17: `guest_write` into a buffer of virtqueue 6 behind the status byte | TBL_GEN 5 |
| M-14 | W-RNG-07 | CHK-COUNT, BEH-03: counter 1 is 1 for 0 | 76 bytes |
| M-17 | W-RNG-05 | CHK-NOTIFY, RNG-03: `available_flags` 0 for 1 | Flags constant |
| M-45 | W-RNG-23, L3 | CHK-CHAIN, DEV-07: `fetch` of an RX queue without a frame | Empty RX rings |
| M-60 | W-RNG-28 | CHK-RING, RNG-10: ERROR at the doorbell | W-RNG-02, TX |
| M-62 | W-RNG-32 | CHK-COUNT, BEH-04: `frame_sent` for TX_LINK | Constant link |
| M-66 | W-VHU-14 | CHK-RING, VHU-07: `notify` without `available_flags` | W-RNG-23, nothing returned |
| M-67 | W-VHU-15 | CHK-REG, BEH-05: a step of 100 ms | 0.5 ms |
| R-03 | M-07 active | The qualification of M-07 fails | Clean device |

M-07 needs the mask: CHK-REG follows the generation of every frame and rejects TBL_OLDEST at
once. The row shows that the damage behind it is seen as well.

M-17 keeps the call of the order function in its place and gives it a value from before the
used index. A call in a wrong place would fail with every chain, also in the neighbor.

R-04 has level L4 and CHK-DRAIN as its check, so it belongs to part 2.

## Limits of these rows

| Not shown | Where |
| --- | --- |
| STOP, ABORT, FORCE, RESUME, RELEASE and a reset with queues that were started | Part 2 |
| Coalescing. In part 1 every returned chain is due for a notification | Part 3 |
| A queue that leaves ERROR | Part 2. Each malformed ring here has its own power-on |
| Order of memory accesses between two processors | [Review of the order functions](ring-order-review.md) |
