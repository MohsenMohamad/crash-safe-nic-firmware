# Stage 3: frozen expectations

Literal stimuli and expected entries for the rows of [stage
3](../handoff/stage-3-verification.md#scope), worked out from the
[specification](../spec/README.md) before the firmware and the device model of this stage
existed. The rows themselves are in [witnesses](witnesses.md) and
[detectors](detectors.md). A later change of a value names its cause and a rule. The
notation and the values of [stage 1](stage-1.md) and [stage 2](stage-2.md) hold here too.

This page has part 1, the first working queue, [part 2](#part-2-life-of-a-queue), the life of a
queue, and [part 3](#part-3-coalescing-exploration-and-packet-capture), fewer notifications, the
exploration and the packet capture. The target property `NIC_PART` of firmware, device model and
adapter decides which rows run. A row of a part that one of them does not have is `NOT_RUN`.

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
| W-RNG-24, L2 | Queue 1, rate 9,765, burst 3,036, three chains Z(1,518, `i`) before START. Q_THROTTLED read 1,000 later, cleared, read. Again after the third `fetch` | From START: frames left at 2,215 and 3,430, the third at 1,245,841. Q_THROTTLED 1, 1, then 1, and 0 behind a clear. With an available index of 303 and a doorbell at 1,000: RUN, `fetch` of the third at 1,243,626 as before, and ERROR with cause 1 at that time. Three chains returned | Two chains: 0 each time |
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
| STOP, ABORT, FORCE, RESUME, RELEASE and a reset with queues that were started | [Part 2](#part-2-life-of-a-queue) |
| Coalescing. In part 1 every returned chain is due for a notification | Part 3 |
| A queue that leaves ERROR | Part 2. Each malformed ring here has its own power-on |
| Order of memory accesses between two processors | [Review of the order functions](ring-order-review.md) |

## Part 2: life of a queue

Rows of the second part: STOP, ABORT, RESUME, RELEASE, FORCE, their deadlines, recovery from
stuck DMA, and a reset with queues that were started. Everything above holds here too.

### Notation of part 2

| Item | Meaning |
| --- | --- |
| *Stuck* | The operation ends only when the test calls `finish_dma` |
| `C(x)` | Time of the access that writes command `x` to Q_CMD |
| `D(state)` | Pass time of the first call that reads this state of the queue. Its deadline is `D` + 20,000 µs |
| *At the deadline* | From 19,900 to 20,100 µs after `D`. An idle system acts in the TIMER pass at the deadline, and a pass for another event at that time may be earlier or later by one pass |
| *Refused*, 11 or 13 | State and Q_HOST stay. One `refused` entry with the state of the host. ERR_STICKY bit 0, FATAL, trace record 2, `0x0000FF02`. EVT_HEAD stays 0, BOOT_COUNT stays 1. 11: the reset came between the read and the command. 13: the state or the enable did |
| *Discarded* | Q_INFLIGHT falls, one `discard`. No used element, no used index, no notification |
| *Reset S3* | `request_reset` at `t0`. ABORT on every queue in RUN, STOPPING or ERROR, RELEASE on every one that is HALTED, once each. Then BEGIN, DEFAULTS and COMMIT of the bank, then RESET_DONE := 1 once and trace record 6. HOST_STATE 0, every queue DISABLED, ERR_STICKY 0 |

A queue with nothing in flight is HALTED at the access of STOP or ABORT. Two events at one
time follow BEH-01: a change by the host, the end of an operation, the timer, the access of
the firmware, the arrival of a frame. So a frame that arrives at the time of a command comes
behind it, and a classification that began earlier and ends at that time comes before it.

A 60-byte frame of a TX queue in RUN: `fetch` at 0, left at 1,048, used index at 2,048.

### Limits of the stimuli of part 2

| Stimulus | Limit | From | Used here |
| --- | --- | --- | --- |
| `set_host_enable` | At any time, also between two accesses of a pass. A queue that is on while DRIVER_OK is set has its rings | VHU-03, VHU-06 | Off, on, off and on at one time, a change every 5 ms |
| `set_ring` | As in part 1. HALTED is allowed too: `next_fetch` may show the new base or the old index, and RESUME ignores the new base | [Queue states](../spec/device-interface.md#queue-states) | Queues in DISABLED only |
| `request_reset` | At any time, also between two accesses. Not again before RESET_DONE | HIF-01 | One, and a second one after the first |
| `set_driver_ok` | Behind RESET_DONE the driver may connect again with new rings | HIF-03 | The same buffers with a new pattern |
| DMA latency | 1 to 200 µs, or stuck | [Parameters](../spec/behavior.md#parameters) | 1,000, 200,000 and stuck |
| `finish_dma` | An operation that has started and not ended, also behind FORCE. Never one that has not started | `interface/testbench.hpp` | 100 before a command, at its time and behind it |
| `hold_old_generation` | On only between passes, off at any time | QUE-08 | A command that waits in step 4 |
| `lose_next` | Any event. A lost TIMER ends in a CPU restart | LOP-09 | TIMER once, for the neighbor of W-CPU-12 |

### Commands of a queue

| Row | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- |
| W-QUE-09, L2 | Every pair of a state and a command on queue 1. STOPPING and ABORTING have a stuck chain, ERROR has 256 in slot 0. The pending bit is cleared before the command | Changed, with the pending bit set and ERR_STICKY 0: DISABLED and START: RUN. RUN, ERROR and STOP: HALTED. RUN, ERROR and ABORT: HALTED. STOPPING and ABORT: ABORTING. HALTED and RESUME: RUN. HALTED and RELEASE: DISABLED. ABORTING and FORCE: HALTED. The other 27: the state and the pending bit stay, ERR_STICKY 1, one `refused` | START and RESUME with host-enable 0, or with DRIVER_OK 0: refused |
| W-QUE-14, L2 | Queue 1, rate 0, three chains Z(1,518, `i`) before START. At 100,000 Q_THROTTLED is read, cleared and read, then STOP | Two `fetch` at 0. Q_INFLIGHT 0, Q_AGE_US 0. Q_THROTTLED 1, and 1 again behind the clear, also in HALTED. HALTED at STOP. `next_fetch` 2, used index 2. Counters 11: 2, 15: 0 | Rate 9,765: `fetch` at 0, 0 and 1,243,626, left at 2,215, 3,430 and 1,245,841. With nothing in flight and the QUEUE bit clear, `lose_next(QUEUE)` before STOP or ABORT: one `lost`, HALTED, and the pending bit is set by the second change. With a stuck chain, STOP, ABORT and FORCE: the bit stays clear, because FORCE is one change |
| W-RNG-31, L2 | Queue 1, rate 9,765, burst 3,036, four chains Z(1,518, `i`). STOP at 5,000. RESUME. 5,000 later a fifth chain and a doorbell | HALTED with Q_THROTTLED 1, `next_fetch` 2. From RESUME: `fetch` of 2 and 3 at 0, Q_THROTTLED 0 until the fifth waits, its `fetch` at 1,243,626. Left at 2,215, 3,430 and 1,245,841. Q_BYTES 7,590 | RELEASE, the rings with base 2, START: the same |
| W-RNG-33, L2 | Queue 1, rate 10,000,000, chains with heads 1, 2 and 3, Z(100, `i`). Data, element and index of the first 200,000. STOP behind the `fetch` | Frames left at 200,080, 200,160 and 200,240. Used index 1, 2 and 3 at 400,080. Elements 1, 2, 3 in this order. HALTED then, one `notify`. `next_fetch` 3 | 1,000 for all: left at 1,080, 1,160, 1,240, used index at 2,080, 2,160, 2,240, one `notify` at 2,240 |
| W-RST-03, L2 | Queue 1 HALTED, reset requested, RESET_DONE := 1. Then without a reset | HOST_STATE stays 1 (without a reset 2), ERR_STICKY 4. After RELEASE the same write is accepted: HOST_STATE 0, ERR_STICKY 0 | Every queue DISABLED: accepted. The same write again: refused |

### STOP, deadlines and recovery

| Row | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- |
| W-QUE-02 | Queue 1, Z(60, 0), index stuck. The host disables the queue. The index ends at `D(STOPPING)` + 19,899 µs. Unit: the time comparison with elapsed 19,999, 20,000 and 20,001 from 0, 5,000,000, `0xFFFFD8F0`, `0xFFFFB1E0` and `0xFFFFFFFF` | STOP and nothing else. HALTED at the end, used index 1, one `notify`, counter 15: 0. Unit: no, yes, yes | Ends at 20,000 µs: HALTED with ABORT or without. Used index + counter 15 = 1, used index = counter 12 |
| W-QUE-03 | Queue 1, Z(60, 0), index stuck, disabled. The index ends at `D(STOPPING)` + 20,101 µs | STOP, ABORT at the deadline, HALTED at the end of the index. Counter 15: 1, 12: 0, used index 0, no `notify`. `next_fetch` 0 | W-QUE-02 |
| W-QUE-04 | The same. The index ends at `D(ABORTING)` + 19,899 µs | STOP and ABORT, no FORCE. The rest as in W-QUE-03 | Ends at + 20,101 µs: FORCE at the deadline. The late end has NO_EFFECT and changes no byte of the used ring, no counter and no index |
| W-QUE-05 | Queue 1, Z(60, 0), data stuck, disabled 1,000 later | STOP, ABORT and FORCE, once each. ABORT and FORCE at their deadlines: not before 20 and 40 ms, HALTED before 60 ms. Counter 15: 1, used index 0 | Data 200,000: STOP only, used index 1 |
| W-QUE-06 | Queue 1, Z(60, 0), data 200,000, disabled at 50,000. At 100,000 enabled, Z(60, 1) and a doorbell | STOP, then RESUME once, not before 201,048. The second `fetch` at RESUME. Used index 2, counter 12: 2, RUN | Not enabled: STOP only, HALTED, used index 1 |
| W-QUE-07 | Queue 1, Z(60, 0), data stuck, disabled. 100 later enabled, Z(60, 1) and a doorbell | STOP, ABORT, FORCE, RESUME, once each, ABORT and FORCE at their deadlines. FORCE and RESUME in one pass. At RESUME `fetch` of head 0 again and of head 1. Counter 15: 1, 12: 2, used index 2 | W-QUE-06 |
| | Queue 1 from index 4 on and always enabled, three chains Z(60, `i`), the element of the first stuck, so that all three frames have left | As above. `next_fetch` 4 behind FORCE. At RESUME the same three heads again. Six frames leave. Counters 11: 6, 12: 3, 15: 3 | |
| W-QUE-12 | PAIRS 4. Queue 0, data stuck, at 0. `02 00 05 00` at 1 ms. Queue 2, data stuck, at 50 ms | CC_DONE once, status `00`, behind the FORCE of queue 0 and before 121 ms. TBL_GEN + 1. Queues 0 and 2: STOP, ABORT, FORCE, RESUME. Queue 8: no command, Q_AGE_US 0 at 50 ms. `next_fetch` 0 of queue 0 | Data 200,000: before 11 ms, no command to a queue |
| W-QUE-13 | `02 00 05 00` that waits in step 4. Queue 8 disabled until HALTED, then enabled | STOP, ABORT, RESUME. CC_STATE 0 at ABORT. `fetch` of head 0 twice, CC_DONE once, with 2, status `00`, one used element | Queue 0, data stuck, the same with FORCE: `discard`, counter 9: 1. The next frame takes head 0 again: element (0, 76), used index 1 |
| W-QUE-16 | Host-enable of queue 1 off and on `[clear of the pending bit → read]` | QUEUE_PENDING 2 again. Two passes serve the queue. No command | Off only: STOP, HALTED |
| W-QUE-20 | Queue 0, first data stuck, Z(60, 0). 1 ms later `02 00 05 00`, whose first status write is stuck too | Queue 0: STOP, ABORT, FORCE, RESUME. Queue 8 the same. CC_DONE 1, then 2. `fetch` of head 0 twice, TBL_GEN 2. One status write before 216 ms, one used element (0, 1), used index 1, one `notify` | Status 1,000: before 121 ms, no command to queue 8, TBL_GEN 1 |
| W-QUE-21 | Queue 0, data stuck, a frame of 64 bytes. The host wants RUN | FORCE and RESUME in one pass, `next_fetch` 0 | Disabled: FORCE is the only command of its pass |
| W-QUE-22 | Queue 1, Z(60, 0), element stuck, and it begins 20,001 µs before the sweep reads Q_AGE_US | The sweep reads 20,001 and writes STOP in its pass. The element ends: used index 1, RESUME once | 1 ns later: it reads 20,000, and no command follows |
| W-LOP-10 | TIME_US `0xFFFFD8F0` at power-on. Queue 1, Z(60, 0), data stuck, disabled at 5 ms, so 5 ms before the wrap. The data ends 35 ms later | STOP. ABORT at the deadline, which lies behind the wrap. Sweeps 9,900 to 10,100 µs apart. HALTED at the end of the data | TIME_US 0: the same |
| W-LOP-12 | Start S3 and nothing else for 100 s | 10,000 sweeps, no lost event, EVT_HEAD 0, BOOT_COUNT 1, no command, nine queues in RUN | An RSS command 3 µs before a sweep is due: the sweep is more than 5 µs late, and nothing else |
| W-CPU-12 | 20,000 requests of `mt19937_64` with seed 17, 30% of them illegal, 0 to 5 µs apart. Illegal are the seven ring errors on the TX and control queues, 256 in the slot of queue 0, and a VLAN above 4,094. Behind an ERROR the host disables the queue, repairs the ring and enables it | Q_ERR takes the values 1 to 7. BOOT_COUNT 1, FW_STATE 1 | `lose_next(TIMER)`, no request: one restart within 130 ms, cause 1 |
| W-SET-10 | Queue 0, frame of 64 bytes, one run for each fault, and for pairs of faults | LENGTH 2 (13 bytes), LINK 3, MODE 4 (other address), VLAN 5, QUEUE 6 (HALTED or reset requested), NO_BUFFER 7 (empty ring). For a pair the lower number. Counter 0: 1, and one of 1 to 10: 1. No `fetch` | No fault: counter 1, `frame_end` 0 |

W-QUE-22 finds the time of the read in a first run, because the specification leaves the place
of a read in its pass open. The element of the second run begins at a time that is counted back
from it, also in the middle of an earlier pass. The latency of the data sets this time.

W-QUE-20 needs both stuck operations, so its limit is the sum of two recoveries and the way of
a command, from CCX-05.

### Races of a queue

| Row | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- |
| W-RAC-03, R3 | Queue 1, Z(60, 0), data 200,000, disabled at 50,000. (a) Chains 1 and 2 with doorbells at 100,000 and 110,000, enabled at 300,000. (b) Chain 1 and a doorbell at `C(STOP)` − 100, and as a host write at `C(STOP)`. (c) The same behind STOP. (d) Three chains Z(1,518, `i`) | (a) No look at the ring before RESUME. Used index 1 and HALTED at 201,048, one `notify`. At RESUME `fetch` of 1 and 2, which leave 1,048 and 1,096 later. (b) `fetch` at the doorbell, used index 2 at 201,096, one `notify` for both, TX_DISCARD 0. (c) As (a). (d) Two `fetch`, `next_fetch` 2, the third at RESUME | Chains 1 and 2 behind RESUME: `fetch` at their doorbells |
| W-RAC-13, R13 | Queue 1 with one waiting chain. The host disables it `[read of Q_HOST → START]`, and at the time of START. The same with RESUME. (e) A bad head and a doorbell `[read of RUN → STOP]` | Refused, 13. No look at the ring. No command until the next enable, then START or RESUME once. (e) ERROR with Q_ERR 2, STOP is legal, HALTED at it | Disabled behind the command: RUN, one `fetch` at the command, STOP, used index 1, one `notify` |
| | Queue 1, Z(60, 0), index stuck, disabled. The index ends (a) `[read of STOPPING → ABORT]`, (b) `[read of ABORTING → FORCE]`, (c) as (b), but the host wants RUN | (a) Refused, 13. HALTED, used index 1, one `notify`, counter 12: 1, 15: 0. (b) Refused, 13. HALTED, counter 15: 1, used index 0. (c) The same pass: Q_RATE 9,765, Q_BURST 3,036, RESUME, `fetch` of head 0 again, then used index 1. No trace record 2 | Ends behind ABORT, or behind FORCE: accepted, `discard`, used index 0 |
| W-RAC-18, R14 | Queue 0, Z(64, 0), index stuck, disabled. The index ends 5,000,000 later at `E`. Enabled at `E` − 1,000, at `E`, at `E` + 1,000 | STOP and RESUME, once each. Used index 1 at `E`, one `notify`, DISCARD 0. Then Z(64, 1): used index 2 | Not enabled: HALTED, no RESUME |
| W-RAC-19, R15, L2 | Queue 0, 200,000 for each operation, a frame of 64 bytes, STOP at `C`. The classification ends at `C` − 100, `C`, `C` + 100. Or the frame arrives at `C` with classification 0. Then the same with RESET_REQ at `C` and ABORT 1,000 later. Then ABORT at `C` without a reset | STOP, end `e` ≤ `C`: `fetch` at `e`, used index 1 and `notify` at `e` + 400,000, counter 1. Else counter 6, `frame_end` `0x106`, no `fetch`, HALTED at `C`. RESET_REQ, `e` = `C` − 100: bytes visible, `discard` at `e` + 200,000, counter 9, `0x109`. Else counter 6, also at `C`. ABORT, `e` ≤ `C`: `fetch` at `e`, bytes visible, `discard` at `e` + 200,000, counter 9, `next_fetch` 0. Else counter 6 | No command, a second frame at `C` + 100: both delivered |
| RESUME, R16 | W-RAC-20 with RESUME in place of START. Queue 1 HALTED, one chain, doorbell 100 before RESUME, at its time, 100 behind it. Then chain and doorbell together 100 behind it | One `fetch`, at RESUME. Then: at the doorbell | No doorbell: one `fetch` at RESUME |

### Reset

Every row but the L2 ones ends as Reset S3 says, with the reset values of the bank and the
address that MAC_ADDR_SET set last. RESET_DONE comes before `t0` + 40 ms.

| Row | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- |
| W-RST-01 | Ten frames. `00 00 01`, `00 01 01`, MT(2, 3), `02 00 05 00`, VLAN 4,094, A, R, both coalescing commands with 8 and 100. Link 1,000,000. Reset. The same again | Reset values, address A. LINK_RATE 1,000,000, counters 0 and 1: 10. TBL_GEN 9, then 10. The second reset: no command to a queue, the same bank | No command before it: the same values |
| W-RST-02 | A frame with classification 200,000. (a) `02 00 05 00` and then the reset, so that the frame holds the generation before. (b) Reset at once | (a) 9 RELEASE, TBL_CTL 1, 2, then no BEGIN before 200,000, then 1, 3, 2. (b) TBL_CTL 1, 3, 2 before it, RESET_DONE not before 200,000. Both: done within 100,000 of the end, `frame_end` `0x106` | No frame: done within 100,000 of `t0` |
| W-RST-06 | Nine queues, data stuck in each, reset | 9 ABORT, 9 FORCE, 9 RELEASE, no STOP. Each FORCE and its RELEASE in one pass. Counters 9: 4, 15: 4 | One stuck chain, also with a change of the enable of queue 3 every 5 ms: one FORCE at its deadline |
| W-RST-07 | Reset at `t0`. The link falls at 1 ms: (a) behind RESET_DONE, (b) before it, because a frame is stuck, (c) as (a), and comes back 100 µs later, (d) as (a), and a second reset follows, (e) as (a), but DRIVER_OK rises at the same time | HOST_STATUS 0, in (c) 1. No `config_notify` while DRIVER_OK is clear. (a) to (c) one at the rise of DRIVER_OK. (d) None. (e) None at the rise, one with the write of HOST_STATUS | Falls before the reset: HOST_STATUS 0, then one `config_notify` at this write, and none at the rise |
| W-RST-08 | A, reset, the driver connects again. F1 to A, then F1 to D | The driver reads A in the configuration space, before and after. F1 to A in virtqueue 0, F1 to D dropped | Power-on: `02 4e 49 43 00 01`. [Linux](#linux-in-part-2) |
| W-RST-09 | RESET_REQ `[COMMIT → CC_DONE]` of `02 00 05 00`, and of A | CC_DONE 1 before the ABORT of queue 8, status `00`, ERR_STICKY 0. No byte for the driver behind RESET_DONE. After A the address is A | Held in step 4 at the reset: no CC_DONE, status `ff`, old address |
| W-RST-11 | W-RST-06 with every event raised again behind each clear, and a frame with classification 200,000 right before DEFAULTS | 9 FORCE. RESET_DONE not before the frame has ended, and before 40 ms | No event raised again and no frame |

### Races with a reset

| Row | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- |
| W-RAC-01, R1 | PAIRS 4. Data 200,000. F1 (queue 0), F2 (queue 4), Z(60, 0) in 1 and 3, `02 00 05 00`. Reset at 50,000 | HOST pass: 9 ABORT, no RELEASE. Next QUEUE pass: RELEASE of 2, 5, 6 and 7. At 200,000: bytes of both frames visible, five `discard`, the pass reads QUEUE_PENDING `0x11B`, RELEASE of the others, bank, RESET_DONE. TBL_GEN 2. Nothing for the driver after `t0`. Used index 0, 0, 0, 0 and 1. Counters 9: 2, 11: 2, 15: 2, 1 and 12: 0. `frame_end` `0x109` | Nothing in flight: the same commands, RELEASE of all in the next QUEUE pass |
| | F1 at `t0`, at `t0` + 100,000 and behind RESET_DONE | `0x106`, counter 6, no `fetch` | |
| | A new TX chain and a doorbell, or a bad head and a doorbell `[RESET_REQ → ABORT]` | No `available_index`, no `fetch`, Q_ERR 0, never ERROR | |
| | One chain in queue 0, 1 or 8. Its index ends between two accesses of the HOST pass | Up to the time of ABORT: used index + 1, `available_flags` and `notify`, returned. Behind it: `dma_end` with NO_EFFECT, `discard`, HALTED then, counter 9 or 15 | |
| | L2: two chains Z(1,518, `i`) at 10,000,000, ABORT at 1,500. In another run FORCE 100 behind it | The second is discarded at ABORT. The first leaves at 2,215 and is discarded then, HALTED then. With FORCE: HALTED at FORCE, and it still leaves at 2,215. In a third run the element of the first of two chains Z(60, `i`) is stuck, ABORT at 10,000, FORCE 100 behind it: the three operations that wait for it end at FORCE, and the element when the test ends it, all with NO_EFFECT. Counters 11: 2, 12: 0, 15: 2, used index 0 | STOP: both leave, at 2,215 and 3,430 |
| W-RAC-02, R2 | Queue 1, Z(60, 0), data stuck, reset. The data ends (a) never, (b) behind FORCE or behind RESET_DONE, (c) `[read of ABORTING → FORCE]` | FORCE at the deadline. The same pass: RELEASE, bank, RESET_DONE. (b) `dma_end` with NO_EFFECT and nothing else. (c) FORCE refused, 13, and the same pass goes on in the same way. Counters 11: 1, 12: 0, 15: 1, one `discard`, used index 0 | Ends at `D(ABORTING)` + 19,800 µs: no FORCE, RESET_DONE in the pass at this time |
| W-RAC-04, R4 | Queues 0 and 1, data stuck, reset with FORCE. The driver connects again with the same buffers, which hold `ee`. New chains with data 200,000. The old data ends 5,000 behind START, or before START | `dma_end` with NO_EFFECT, no `guest_write`. The buffer holds `ee` until the new frame. Q_INFLIGHT 1, used index 0, then 1. Counters 9: 1, 15: 1 | Ends 5,000 before FORCE: the old bytes are written, `discard`, no FORCE for this queue |
| W-RAC-06, R6 | `02 00 05 00` that waits for a frame of the old settings, reset. (a) Behind COMMIT, (b) before BEGIN | CC_STATE 0 at the ABORT of queue 8, `discard` at it. No CC_DONE, no status byte, used index 0, VLAN filter empty. (a) TBL_GEN 2. (b) No BEGIN before the frame has ended, TBL_GEN 1 | Used index before the reset: status `00`, one `notify`. CC_DONE before ABORT: accepted |
| W-RAC-10, R10 | PAIRS 4. Queue 2 ABORTING, 0 STOPPING, 1 HALTED, 3 ERROR, 4 DISABLED, 5 to 8 RUN. Reset 10 ms after `D(ABORTING, 2)` | HOST pass: ABORT on 0, 3, 5, 6, 7, 8, RELEASE on 1, nothing for 2 and 4. FORCE of 2 at its own deadline, of 0 at its new one, each with RELEASE. 6 ABORT, 8 RELEASE, 2 FORCE. DISCARD 2. Q_ERR of 3 stays 2. With the element of queue 0 stuck in place of the data: if it ends at ABORT, the index follows at once: refused, 13. If it ends before the reset: delivered, no ABORT | No reset: ABORT of 0 and FORCE of 2 at their deadlines, nothing else |
| W-RAC-11, R11 | Queue 1 with one waiting chain. Reset `[read of HOST_STATE → START]`. The same with RESUME | Refused, 11. No look at the ring, no second try. START: 8 ABORT, 8 RELEASE. RESUME: 8 ABORT, 9 RELEASE | Reset behind the command: `fetch` at it, 9 ABORT, 9 RELEASE. Empty ring: no `fetch`, also at a later doorbell |
| W-RAC-14 | `02 00 05 00` in the slot at `T`, CTRL raised again behind each clear. (a) Reset at `T`, HOST first. (b) Reset `[EV_PENDING → clear of CTRL]` | (a) No CC_DONE, TBL_GEN + 1. (b) CC_DONE 1 is accepted, TBL_GEN + 2. Both: the bank is committed behind the last RELEASE and before RESET_DONE | Command over before the reset: the same bank |
| W-RAC-21, R6 | `02 00 05 00`, (a) status 200,000, reset 50,000 behind CC_DONE. (b) Status stuck, no reset, ends 5 ms after ABORTING is read. (c) ABORT with the command in the slot, then on, off and on before RESUME | (a) `00` is written, `discard` and HALTED then. No used element, never fetched again. (b) STOP by the sweep, ABORT, RESUME. The same head again at RESUME, CC_DONE 1 and 2, TBL_GEN + 2, two status writes, one used element. (c) No RELEASE, no START, one RESUME, one status byte | ABORT behind the used index: returned, not fetched again |

In W-RAC-10 the count of ABORT and RELEASE starts at the reset. In W-RAC-02 the second pass that
a refused command causes is no fault: it writes the trace record and serves an early sweep.

### Linux in part 2

W-RST-08 in the guest of W-GST-07. The guest sets the address `02:11:22:33:44:55`, sends 10
pings, unbinds and binds the driver, and sends 100 pings.

| Seen at | Expected |
| --- | --- |
| Guest | The new driver shows the same address without a command. 10 of 10 and 100 of 100 answers to `ping -i 0.02 -s 1400`. A kernel without a warning |
| Record | One reset between the two groups, a second `driver_ok` with the same features, 110 echo requests in order, one MAC_ADDR_SET with this address, each `control` with status 0, and at the end `returned` equal to `fetched` for each virtqueue |

The neighbor runs the same steps with `fixed_device`, so that a failure of the guest or of the
test is not taken for one of the card. This device [keeps no address](../plan.md#fixed-answer-device),
so the new driver shows `02:4e:49:43:00:01` there, and all pings are answered as well.

### What stays free in part 2

- in which place of a pass the firmware reads the time, before the state of the queue or behind it
- one more call of the reconciler in a TIMER pass that comes from an older deadline of the queue
- one more QUEUE pass behind each command, because every new state sets the pending bit
- the `level` entry for a HALTED at the access of STOP or ABORT, in front of the write or behind it
- the order of `discard` and `dma_end` at the time of FORCE
- behind `finish_dma`, whether `peek` shows Q_THROTTLED before or behind the look at the ring. Every access and every later moment shows the look
- whether a chain without a doorbell is seen earlier, for example at the end of another one. Once the queue has read an index that covers it, Q_THROTTLED follows the limiter
- a TIMER pass at the old deadline that calls the reconciler, although the sweep before it has read HALTED
- ABORT or no ABORT, and FORCE or no FORCE, for an operation that ends at the deadline
- the order of the queues, and which of several waiting commands a pass writes first
- more than one `available_index` at one look at the ring
- what `next_fetch` gives in ABORTING

### Defects of part 2

| ID | Test and trigger | Check, rule and entry | Neighbor |
| --- | --- | --- | --- |
| F-09 | W-RAC-06, a command that waits | CHK-ACK, CCX-03: CC_DONE for an empty slot | Command over before the reset |
| F-12 | W-LOP-10 | CHK-QUEUE, QRC-01: ABORT at the wrap | TIME_US 0 |
| F-13 | W-QUE-07. CHK-QUEUE masked | CHK-TIME, QRC-03: no ABORT 100 µs after the deadline | W-QUE-06, nothing stuck |
| F-14 | W-QUE-02 | CHK-QUEUE, QRC-01: ABORT after 10 ms | W-QUE-16, nothing in flight |
| F-15 | W-RST-02 (b) | CHK-BANK, HRS-01: RESET_DONE while a frame holds the old settings | No frame |
| F-16 | W-RAC-14 (a) | CHK-BANK, HRS-01: DEFAULTS with a queue that is not DISABLED | W-RAC-10 without a reset |
| F-17 | W-RST-01 | CHK-BANK, RST-03: one coalescing word | Bank unchanged |
| F-18, F-88 | W-QUE-01 | CHK-RATE, QRC-04: START without the write before it | W-CTL-01, no queue is started |
| F-55 | W-RST-06, a change every 5 ms | CHK-TIME, LOP-05: no FORCE 100 µs after the deadline | One stuck queue |
| F-92 | W-RAC-10 | CHK-QUEUE, QRC-01: no ABORT in a call that reads STOPPING and RESET_REQ | No reset |
| F-94 | W-QUE-06 | CHK-QUEUE, QRC-01: no RESUME in a call that reads HALTED and the enable | W-RAC-18, enabled in HALTED |
| F-107 | W-QUE-20 | CHK-ACK, CCX-03: the number of the first run | Queue 0 stuck only |
| M-02 | W-QUE-02 | CHK-NOTIFY, COA-05: HALTED with a returned chain and no `notify` | W-QUE-05, nothing returned |
| M-03 | W-RAC-04 | CHK-DMA, RNG-05: `guest_write` without a chain | Ends before FORCE |
| M-06 | W-RAC-11 | CHK-REG: DRIVER_OK behind the request | W-RAC-10 without a reset |
| M-10 | W-RAC-03 | CHK-CHAIN, DEV-11: RESUME without a look at the ring | W-QUE-02, no RESUME |
| M-11 | W-RAC-21 (b). CHK-RING masked | CHK-CHAIN, DEV-11: the command is not fetched again | W-QUE-20, no ABORT of queue 8 |
| M-30 | W-RST-03 | CHK-REG, DEV-04: HOST_STATE behind RESET_DONE | All DISABLED |
| M-31 | W-RAC-01, a new chain. CHK-RING masked | CHK-CHAIN, QUE-06: `fetch` behind the request | No new chain |
| M-37 | W-QUE-16 | CHK-REG, DEV-04: pending bit 0 after a change of the enable | W-CTL-01, no change of an enable |
| M-38 | W-QUE-09 | CHK-REG, DEV-04: Q_STATE behind STOP in HALTED | STOP in RUN |
| M-39 | W-RAC-01 | CHK-REG: TBL_OLDEST behind the `discard` | W-RAC-02, a TX chain |
| M-48 | W-QUE-20 | CHK-COUNT, queue registers: Q_AGE_US of a command that waits | W-QUE-02, no command |
| M-55 | W-RST-08 | CHK-NOTIFY, HIF-04: `config_notify` while DRIVER_OK is clear | W-RST-03, no change of the status |
| M-61 | W-RNG-31 | CHK-COUNT, DEV-08: Q_THROTTLED behind RESUME | START after RELEASE |
| M-63 | W-RAC-01, a frame at `t0` + 100,000 | CHK-COUNT, BEH-03: counter 7 in place of 6 | No frame behind `t0` |
| M-65 | W-RNG-33 | CHK-RING, DEV-07: element of the second chain first | 1,000 for all |
| R-04 | A run whose last used element is missing | CHK-DRAIN, SYS-06: a fetched chain that never came back | Complete record |
| R-06 | W-QUE-05, a clock that stands still in STOPPING | CHK-HARNESS: fewer than two judged deadlines | Nothing in flight |

M-11 and M-31 need the mask, because CHK-RING rejects the missing or the forbidden look at the
ring before the chain is judged. M-39 shows itself in a register first. A changed record shows
that CHK-CHAIN, QUE-08, sees a generation without an owner as well.

### Limits of the rows of part 2

| Not shown | Where |
| --- | --- |
| Coalescing across STOP and ABORT, W-RAC-05 and W-RAC-16 | Part 3 |
| CPU restart in any state of a queue | Stage 4 |
| The order of memory accesses between two processors | [Review of the order functions](ring-order-review.md) |

## Part 3: coalescing, exploration and packet capture

Everything above holds here too. The rules are COA-01 to COA-05 with their
[table](../spec/host-interface.md#notification-coalescing), TBL-02 and RNG-03.

### Notation of part 3

| Item | Meaning |
| --- | --- |
| (`p`, `u`) | `max_packets` and `max_usecs` of the queue in the active bank |
| *Used at `t`* | The used index becomes visible at `t` |
| *Notified at `t`* | One `available_flags` and, if bit 0 is 0, one `notify` for the queue at `t`. A row that says how often names every one |
| *Waiting* | A chain is used, and no notification has been due since |
| `t0` | 10,000 after the mark. The rows about notifications count from here |

The L2 rows run on virtqueue 0 and again on virtqueue 1, each started with rate 10,000,000 and
burst 3,036. A chain that shall be used at `t` begins earlier:

| Queue | Stimulus | Arithmetic |
| --- | --- | --- |
| 0 | Z(60, `i`) arrives at `t` − 2,000, classification 0 | Data 1,000, element and index 1,000 |
| 1 | Chain Z(60, `i`) and a doorbell at `t` − 2,048 | Data 1,000, wire 48, element and index 1,000 |

A setting before `t0` is one transaction before the first chain. A COMMIT *at `t`* is the access
at `t`, and BEGIN, the packets and the microseconds of the queue are written 300, 200 and 100
before it. The test feeds the watchdog.

### Limits of the stimuli of part 3

| Stimulus | Limit | From | Used here |
| --- | --- | --- | --- |
| `COAL_TX_SET`, `COAL_RX_SET`, coalescing words | Any two values from 0 to `0xFFFFFFFF` | COA-02 | 0, 1, 2, 3, 4, 5, 8. 0, 20, 50, 51, 100, 1,000, 1,000,000. `0xFFFFFFFF` for both |
| `expire_coalescing` | A queue that exists, at any time, also between two accesses. Nothing happens in a queue without a running timer: nothing waits, a value is 0, or the queue is not in RUN or ERROR. The control queue never has one | `interface/testbench.hpp` | At the end of each L3 row, so that nothing waits |
| `avail.flags` | 0 or 1 at any time, as in part 1 | RNG-03 | 1 until 20,000 |
| `request_reset`, `finish_dma`, `set_host_enable` | As in part 2 | | |
| `ring_doorbell` | In every state, also between RESET_DONE and DRIVER_OK | QUE-03 | All nine queues |
| `PowerOn.time_us` | Any value | DEV-01 | So that TIME_US is 1,000 at `t0` |
| `save`, `restore` | Between two calls of `run_pass` only. The caller restores guest memory itself | `interface/testbench.hpp` | The explorer only |

### Count and time

L2. Settings in packets and µs, all times in ns from `t0`.

| Row | Setting, and chains used at | Notified at | Neighbor |
| --- | --- | --- | --- |
| W-COA-01 | (4, 100). 0, 10,000, 20,000 | 100,000 | A fourth at 30,000: 30,000, and not at 100,000. A fifth at 40,000 as well: 140,000 |
| W-COA-02 | (4, 100), and in another run (5, 100). 0, 10,000, 20,000, 100,000 | 100,000 only, behind the fourth used index. Nothing at 200,000 | The fourth at 101,000: 100,000 and 201,000 |
| W-COA-03 | (0, 100), and in another run (4, 0). 0, 10,000, 20,000 | 0, 10,000, 20,000 | (1, 100): the same |
| W-COA-04 | (4, 1,000). 0, 10,000, 20,000. COMMIT of (3, 1,000) at 50,000 | 50,000 | COMMIT of (4, 51): 51,000 |
| W-COA-05 | The same with COMMIT of (4, 50), of (4, 20) and of (0, 0), one run each | 50,000 | COMMIT of (5, 1,000): 1,000,000 |
| W-COA-06 | TIME_US 1,000 at `t0`, (2, `0xFFFFFFFF`). 0 | Nothing until 10,000,000,000, and then at 4,294,967,295,000. A sum of 32 bits would be 999 µs | A second at 10,000,000,000: at this time |
| W-COA-10 | (2, 100). `avail.flags` 1. 0, 10,000. The host clears the flags at 20,000. 200,000, 210,000 | 10,000 without `notify`, 210,000 with it. Nothing at 100,000 | Flags 0: `notify` at 10,000 and 210,000 |
| | (4, 100). The same without the chain at 10,000 | 100,000 without `notify` if the flags are 1 until 150,000. 300,000 with it | Flags 0: `notify` at 100,000 and 300,000 |

In W-COA-02 the setting (4, 100) makes count and time due together, and (5, 100) leaves it to the
time alone. In both the chain counts first, because completions come before timers. In W-COA-05
the first unreported chain is 50 µs old at the COMMIT, so 50 has just been reached and 20 is over.

### Queues that stop

L2 unless a row says L3. `C(x)` is the time from `t0` at which the test writes the command.

| Row | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- |
| W-COA-08 | (4, 1,000). One chain used at 0. STOP at 10,000 | Notified once, at 10,000. HALTED at 10,000. Nothing at 1,000,000 | A second chain with stuck data. STOP at 10,000, ABORT at 20,000, the data ends at 30,000: `discard`, HALTED and notified once at 30,000. RESET_REQ at 25,000: nothing |
| W-COA-11 | (2, 1,000). Four chains in flight, used at 10,000, 20,000, 30,000 and 40,000. STOP at 0 | Notified once, at 40,000, with HALTED. Used index 4 | RUN: 20,000 and 40,000. A fifth chain with head 256 is looked at at 5,000: ERROR, Q_ERR 2, and 20,000 and 40,000 |
| W-RAC-05, R5 | (4, 100). Chain 1 used at 0, chain 2 in flight until 150,000. STOP at 90,000 | Nothing at 100,000. Notified once, at 150,000, with HALTED | RESET_REQ at 95,000 and ABORT at 96,000: `discard` and HALTED at 150,000, no `available_flags` |
| | STOP at 100,000, and at 110,000 | Notified at 100,000 and at 150,000 | |
| | ABORT at 90,000 | Chain 2 is discarded at 150,000. Notified once, then | |
| | ABORT at 100,000, and at 110,000 | Notified once, at 100,000. Nothing at 150,000 | |
| W-RAC-16, L3 | `06 00` with (8, 1,000,000). Queue 1, Z(60, 0) to Z(60, 3) with one doorbell at 0, the data of the fourth stuck. The host wants RUN | Used index 3 at 2,144. STOP, ABORT, FORCE, RESUME, once each. Notified once until then, at `C(FORCE)`. The fourth head is fetched again at RESUME, used index 4 at `C(RESUME)` + 2,048, notified 1,000,000,000 later. Counters 11: 5, 12: 4, 15: 1 | RESET_REQ at 5,000,000: ABORT, FORCE, RELEASE. No `available_flags` |

In W-RAC-05 STOP at 100,000 comes behind the timer of this time, because a firmware access comes
behind the timers. In W-COA-11 and W-RAC-05 the latency of the index alone differs: the data of
all chains has ended before the first command, so that nothing else waits.

### Settings of the driver

L3, from the mark, commands through queue 8.

| Row | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- |
| W-SET-08 | `06 01` with (4, 1,000). Z(60, `i`) at 0, 10,000 and 20,000. `06 01` with (3, 1,000) at 50,000 | Queue 0 is notified once, at the time of COMMIT, before the next access | `02 00 05 00`: nothing at COMMIT, notified at 1,002,000 |
| W-COA-07 | `06 00` with (4, 100), `06 01` with (0, 0). Each TX queue gets Z(60, `i`) at 0 and 10,000. Each RX queue gets Z(60, `i`) at two times 10,000 apart, by RSS with `unclassified` 0 to 3 | RX queues: at each used index. TX queues: 2,048 + 100,000 = 102,048 and not at 2,048 or 12,048 | The settings exchanged: TX at 2,048 and 12,048. RX once, 100,000 after the first used index |
| W-COA-09 | Both commands with `0xFFFFFFFF` twice. `02 00 05 00`. Z(60, 0) arrives at the time of CC_DONE, so that both used indices are visible 2,000 later | Queue 8 is notified at its used index | Queue 0 at the same time: used index 1, not notified |
| W-RST-04 | `06 00` with (4, 1,000). Z(60, 0) in queue 1 at 0, used at 2,048. Reset at 10,000. Behind RESET_DONE new rings with one chain in every TX queue and `02 00 05 00` in queue 8, all queues enabled and a doorbell on all nine. DRIVER_OK 2,000,000 later | From the reset to DRIVER_OK no `available_flags`, no `notify`, and behind RESET_DONE no `available_index` and no `fetch`. Used index 0 in the new rings | From DRIVER_OK on every chain is served, and each is notified at its used index, because the reset has set both values to 0 |

### What the exploration asks

The [explorer](plan.md#exhaustive-small-profile) moves through states that no single run
reaches in this order, and it changes times in the firmware state. So the checks of deadlines and
counts cannot follow it. It asks only for these three statements, and
[host/checks](../../host/checks/README.md#exploration) says how.

| Statement | Holds if |
| --- | --- |
| INV-1 | Behind the time at which a queue is HALTED or DISABLED it has no `guest_write`, `used_element`, `used_index` and `notify` until START or RESUME. Behind RESET_DONE no queue has one, and there is no `config_notify` until DRIVER_OK. Entries at the time of HALTED belong to the stop |
| INV-2, settings | Behind each COMMIT the active bank is the old set, the one that a pending command makes of it, or, while a reset is requested, the reset values with the address of one of them. At the used index of a command it is the one that the command makes. At RESET_DONE it is the reset values |
| INV-2, chains | A `used_index` or a `discard` names a chain that was fetched and has not ended |
| INV-3 | In the graph of all states without changes by the host: from each state one is reachable that is *as wanted*, and one without a pending command. No cycle avoids it for ever, although each running deadline expires at some time and each operation ends or is forced |

*As wanted*: with a reset requested nothing is. Otherwise each queue with its enable and
DRIVER_OK is in RUN or ERROR, and each other queue is DISABLED or HALTED. ERROR counts, because
only the host ends it. A command is *pending* until its used index, as long as its queue can
serve it: with its enable and DRIVER_OK, without a requested reset and not in ERROR.

### Packet capture with Linux

W-GST-07 runs again with `--capture wire.pcap`. The capture is judged against the record of the
same run.

| Seen in the file | Expected |
| --- | --- |
| First 24 bytes | `4d 3c b2 a1 02 00 04 00 00 00 00 00 00 00 00 00 ff ff 00 00 01 00 00 00` |
| Each record | Nanoseconds below 1,000,000,000, both lengths equal, from 14 to 65,535, and all their bytes are there. The file ends behind a whole record |
| Times | Never earlier than the record before |
| Echo requests | Each one of the record once, in the same order, with 1,400 bytes behind the ICMP header and right checksums |
| Echo replies | One behind each request, with the same identifier, number and bytes |
| Everything else | Allowed: ARP, IPv6 and whatever else the guest sends |

The guest sees what it sees without the option. The neighbor is a run of the same steps
without it: no file.

### What stays free in part 3

- the order of the entries of different queues at one time, also of their notifications at one COMMIT
- the place of `available_flags` among the used indices of one time, as long as the number of reads is right
- the place of `available_flags` and `notify` at HALTED: before or behind the `level`, the `discard` and the `dma_end` of this time
- whether `expire_coalescing` acts inside the call or when the machine goes on. So the host can write to the ring in between, and a chain that `finish_dma` ends at the same time is covered or begins a new count
- the order of a coalescing timer, the firmware timer and the limiter at one time
- in the capture, the order of two frames of one time

A used index that is visible at the time of the timer without any doing of the test is not
free: it comes first.

### Defects of part 3

| ID | Test and trigger | Check, rule and entry | Neighbor |
| --- | --- | --- | --- |
| M-49 | W-RAC-16, HALTED at FORCE | CHK-NOTIFY, COA-05: three waiting chains and no read of `avail.flags` | The same with a reset |
| M-53 | W-RAC-05, STOP at 90,000 | CHK-NOTIFY, COA-05: read of `avail.flags` at 100,000 | W-COA-08, the timer is due after HALTED |
| M-54 | W-COA-10 | CHK-NOTIFY, RNG-03: read of `avail.flags` at 100,000 with nothing waiting | Flags 0 |

M-01, M-02, M-13 and M-29 belong to the [mutation
run](detectors.md#rows-that-the-mutation-run-replaces). The samples of CHK-NOTIFY find them too.

### Limits of the rows of part 3

| Not shown | Where |
| --- | --- |
| A CPU restart while a notification waits | Stage 4 |
| What Linux does with fewer interrupts | Stage 5 |
| INV-1 to INV-3 on the real parts | The explorer of the random host |
