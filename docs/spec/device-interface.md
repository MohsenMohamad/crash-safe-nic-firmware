# Device interface

This is the boundary between firmware and device model. Registers are 32-bit and
little-endian and accept only aligned 32-bit access. Reserved bits read 0 and
ignore writes. These accesses fail the running test: an unlisted offset, an
unaligned address, a write to a read-only place and a read of a write-only one.

A write of an unlisted value is ignored, and an unlisted Q_CMD code is an
illegal command. Power-on values are 0 unless a table states another. W1C means
that writing 1 to a bit clears it. A register write takes effect before the next
device access.

## Address map

| Base | Size | Content |
| --- | ---: | --- |
| `0x40000000` | 4 KiB | Registers |
| `0x40001000` | 4 KiB | Settings bank window |
| `0x40010000` | 4 KiB | Control command window, read-only |
| `0x40020000` | 256 B | Mailbox request, read-only |
| `0x40020100` | 256 B | Mailbox reply |
| `0x40020200` | 512 B | Asynchronous event ring |
| `0x40030000` | 8 KiB | Retained RAM |
| `0x80000000` | 128 KiB | CPU RAM, RV32 build. Code, data and stack. The start address is `0x80000000`, except in the [update extension](update.md#added-hardware) |

## Global registers

| Offset | Name | Access | Power-on | Meaning |
| --- | --- | --- | --- | --- |
| `0x000` | HW_ID | R | `0x4E494331` | Model identity |
| `0x004` | HW_CAPS | R | profile | Bits 7:0 `P`, 15:8 interface version = 1, 23:16 unicast entries, 31:24 multicast entries. The address map has room for `P` from 1 to 4, 16 unicast and 32 multicast entries |
| `0x008` | START_CAUSE | R | 0 | 0 power-on, 1 watchdog, 2 software, 3 panic |
| `0x00C` | BOOT_COUNT | R | 1 | CPU starts since power-on |
| `0x010` | SW_RESTART | W | | `0x52535430` restarts the CPU with cause 2. Other values are ignored |
| `0x014` | TIME_US | R | 0 | Virtual time in µs, modulo 2^32 |
| `0x018` | TIME_S | R | 0 | Virtual time in whole seconds |
| `0x01C` | TIMER_CMP | RW | 0 | Compare value |
| `0x020` | TIMER_ON | RW | 0 | Bit 0 arms the timer |
| `0x024` | WDOG_FEED | W | | Any write restarts the 100 ms watchdog. A CPU start restarts it too |
| `0x028` | FW_STATE | RW | 0 | 0 starting, 1 ready, 2 failed |
| `0x02C` | PANIC | W | | Any write restarts the CPU with cause 3 |
| `0x040` | EV_PENDING | R/W1C | 0 | Event bits, below |
| `0x044` | QUEUE_PENDING | R/W1C | 0 | One bit per virtqueue |
| `0x048` | ERR_STICKY | R/W1C | 0 | Interface misuse, below |
| `0x060` | HOST_STATE | R | 0 | Bit 0 RESET_REQ, bit 1 DRIVER_OK |
| `0x064` | RESET_DONE | W | | Write 1 to report the reset complete |
| `0x068`, `0x06C` | FEAT_OFFER | RW | 0 | Offered features, low and high word |
| `0x070`, `0x074` | FEAT_DRIVER | R | 0 | Negotiated features. Set when DRIVER_OK rises, and unchanged at any other time |
| `0x078` | LINK_STATE | R | 1 | Bit 0 up |
| `0x07C` | LINK_RATE | R | profile | kbit/s. Keeps the last rate while the link is down |
| `0x080` | HOST_STATUS | RW | 0 | Configuration space `status`. Bit 0 link up, the others are reserved. A changed value notifies the host once if DRIVER_OK is set. Otherwise [HIF-04](host-interface.md#configuration-space) decides |
| `0x0A0` | CC_STATE | R | 0 | Bit 0 FULL, bit 1 TRUNCATED, 31:16 bytes in the window including class and command |
| `0x0A4` | CC_SEQ | R | 0 | Number of the command in the slot. Rises by 1 at every fetch into the slot |
| `0x0A8` | CC_DONE | W | | Bits 15:0 low half of CC_SEQ, 23:16 status byte. Empties the slot: CC_STATE becomes 0, and CC_SEQ stays. Refused for an empty slot or a wrong number. The host gets any status byte as it is |
| `0x0C0` | MB_STATE | R | 0 | Bit 0 FULL, 31:16 received bytes |
| `0x0C4` | MB_DONE | W | | Write 1 to publish the reply and empty the slot |
| `0x0C8` | EVT_HEAD | RW | 0 | Number of asynchronous events written |

Power-on ends with the first CPU start, to which DEV-03 and DEV-06 apply.
BOOT_COUNT 1 already counts it. The power-on values of EV_PENDING and
QUEUE_PENDING are those before it.

- **DEV-01** The timer fires once when it is armed and `(i32)(TIME_US - TIMER_CMP) ≥ 0`, including at the moment of arming. Firing disarms it.
- **DEV-02** Raising RESET_REQ clears DRIVER_OK.
- **DEV-03** A CPU start changes only START_CAUSE, BOOT_COUNT, TIMER_ON (0), FW_STATE (0), the pending bits (DEV-06), the watchdog and an open settings transaction (discarded).

## Events

| Bit | Event | Level it refers to |
| ---: | --- | --- |
| 0 | FATAL | ERR_STICKY |
| 1 | HOST | HOST_STATE |
| 2 | QUEUE | Any bit in QUEUE_PENDING. Read-only here |
| 3 | CTRL | CC_STATE.FULL |
| 4 | TABLE | TBL_OLDEST equals TBL_GEN |
| 5 | TIMER | Timer fired |
| 6 | MBOX | MB_STATE.FULL |
| 7 | LINK | LINK_STATE or LINK_RATE |

- **DEV-04** The hardware sets a bit at every change of the level. Setting a set bit has no further effect.
- **DEV-05** Firmware clears a bit first and reads the level afterwards. For QUEUE the bits are those of QUEUE_PENDING, and the levels are Q_STATE and Q_HOST.
- **DEV-06** A CPU start clears TIMER and sets every other event bit and every queue bit.

The level of FATAL, HOST and LINK is the value of the named registers. So a second
bit in ERR_STICKY sets FATAL again, and so does clearing one. The extra pass finds
0, or the bits that are left.

DEV-05 prevents a lost change. If firmware read the level first, a change
between the read and the clear would be erased.

## Queue registers

Virtqueue `q` uses base `0x200 + 0x40·q`. Even indices below 2`P` are RX, odd
ones are TX, and 2`P` is the control queue.

| Offset | Name | Access | Meaning |
| --- | --- | --- | --- |
| `+00` | Q_STATE | R | State code, below |
| `+04` | Q_CMD | W | Command code, below |
| `+08` | Q_HOST | R | Bit 0 host-enabled |
| `+0C` | Q_INFLIGHT | R | Chains fetched and not yet returned or discarded |
| `+10` | Q_ERR | R | Cause code from the [ring table](host-interface.md#rings), 0 if none |
| `+14` | Q_RATE | RW | TX limit in kbit/s. Power-on 0. 0 blocks every frame that needs tokens |
| `+18` | Q_BURST | RW | TX bucket depth in bytes. Power-on 3,036 |
| `+1C` | Q_BYTES | R | Bytes of the frames in returned chains, modulo 2^32. Chains with BUFFER_SIZE or TX_LENGTH and control chains add nothing |
| `+20` | Q_THROTTLED | R/W1C | Bit 0: the limiter held a waiting frame since the last clear. Reads 1 as long as a frame is held |
| `+24` | Q_AGE_US | R | Time since the oldest unfinished DMA operation of the queue started, 0 if none |

- **DEV-07** An RX queue fetches a chain only for a frame that selected it. A TX queue has at most 8 chains in flight (small profile 2), the control queue 1. A queue returns its chains in the order in which it fetched them, and frames of one TX queue leave in that order.
- **DEV-08** A frame passes the [limiter](#limiter-and-wire) when the bucket holds at least its length. START and RESUME fill the bucket and clear Q_THROTTLED. A lower Q_BURST cuts the stored tokens at once. TX_LENGTH frames use no tokens, pass at any rate and are not counted in Q_BYTES. TX_LINK frames do both.
- **DEV-09** The wire sends at LINK_RATE. If the limiters release more, ready frames leave in round-robin order over the queues.

### Chains and DMA

A chain goes through these steps. Only a *DMA operation* takes time to complete. The
name of the operation is in bold.

| # | Step | RX queue | TX queue | Control queue |
| ---: | --- | --- | --- | --- |
| 1 | Look at the ring | When a frame has selected the queue | When the queue enters RUN, at a doorbell, and when a chain ends | As TX |
| 2 | Validate the next chain | [RNG-10 to RNG-16](host-interface.md#rings) | Same | Same |
| 3 | Wait for tokens | | DEV-08 | |
| 4 | Fetch: Q_INFLIGHT and the next index rise by 1 | | TX fetched rises by 1 | |
| 5 | Move the bytes | **Data**: header and frame are written | **Data**: header and frame are read | **Data**: the command is read. It then fills the slot |
| 6 | Work | | The frame waits for its turn and leaves on the wire | The command runs. CC_DONE starts **status**, the write of the status byte |
| 7 | Return the chain | **Element** and **index** | Same | Same |
| 8 | End: Q_INFLIGHT falls by 1 | The used index is visible | Same | Same |

A chain with BUFFER_SIZE or TX_LENGTH has no operation **data** and skips step 6.

- **DEV-10** The operations **element** and **index** of a chain start together, as soon as its steps 5 and 6 are over and the chain fetched before it has started its own. Each takes its own latency, but is not visible before every element and index that the queue started earlier. So an element is visible before its index, and an index covers one chain more than the one before.
- **DEV-11** A TX or control queue that looks at its ring fetches as long as the ring has a chain, the limiter lets it pass and DEV-07 leaves a place. Without a free place, or while a chain waits for tokens, it does not look. As soon as the waiting chain is fetched the queue goes on and reads the available index again, so a doorbell in between counts then. Whether a chain without a doorbell is seen earlier is open. If the limiter holds one that was seen, Q_THROTTLED is 1 as for any other.
- **DEV-12** An operation has its whole effect at the moment at which it ends, and none before.

Reads of the available index, a ring entry, descriptors, `avail.flags`, and the used
index at START take no time and are no operations. The device has one place for each
unfinished chain and limits nothing else, so operations of any number of chains overlap.

A chain is valid or not as it was when the device looked at it. While it waits for
tokens the device keeps what it has read, and the queue stays in RUN even if the ring
behind this chain has become bad (RNG-10). When the queue leaves RUN the copy is
dropped, and the chain is looked at again after the next RESUME.

Q_AGE_US is floor(age / 1,000 ns) of the oldest unfinished operation. An operation that
waits only for an earlier one by DEV-10 is unfinished. A control chain has no unfinished
operation while its command waits in the slot, so its age is 0 then.

With a latency of 1 to 4 µs, 8 chains keep a link of 10,000,000 kbit/s busy with frames
of 1,518 bytes: a chain needs at most 4 + 1.215 + 4 = 9.215 µs besides the frames before
it, and 8 frames last 9.72 µs. If the index had to wait for the element to finish, it
would be 13.215 µs.

### Limiter and wire

The bucket is exact. It counts in millionths of a bit, so Q_RATE is what flows in per
nanosecond, and a frame of `n` bytes needs 8,000,000 · `n`. The frame passes at the first
whole nanosecond at which the bucket holds that much. A new Q_RATE applies from its write
on. What flowed in before stays. A higher Q_BURST adds no tokens.

A frame is *ready* when its data is read and every earlier frame of its queue has left the
wire or was dropped. At this moment the link state decides about TX_LINK (BEH-04). A
ready frame leaves even if the link goes down later. The wire takes the ready frame of
the next queue after the one that it served last. After power-on the lowest queue is
first. A frame occupies the wire for 8,000,000 · `n` / LINK_RATE nanoseconds, rounded up,
with the rate at its beginning.

| Example | Arithmetic |
| --- | --- |
| Tokens for 1,518 bytes at 9,765 kbit/s | 12,144,000,000 / 9,765 = 1,243,625.2: 1,243,626 ns |
| The same frame on the wire, 10,000,000 and 1,000,000 kbit/s | 1,214.4: 1,215 ns. 12,144 ns |

### Queue states

| Code | State | Fetches | DMA allowed |
| ---: | --- | --- | --- |
| 0 | DISABLED | No | No |
| 1 | RUN | Yes | Yes |
| 2 | STOPPING | No | Yes. Finishes everything that was fetched |
| 3 | ABORTING | No | Yes, but no used element and no used index becomes visible |
| 4 | HALTED | No | No |
| 5 | ERROR | No | Yes. Finishes everything that was fetched |

| Command | Legal in | Effect |
| --- | --- | --- |
| 1 START | DISABLED, host-enabled, DRIVER_OK | RUN. The next fetch is the configured base. The used index is read from the used ring. Q_ERR = 0 |
| 2 STOP | RUN, ERROR | STOPPING |
| 3 ABORT | RUN, STOPPING, ERROR | ABORTING |
| 4 RESUME | HALTED, host-enabled, DRIVER_OK | RUN. Indices kept. Q_ERR = 0 |
| 5 RELEASE | HALTED | DISABLED. The device forgets its indices and Q_BYTES stays. The configured base is a value of the host and stays |
| 6 FORCE | ABORTING | HALTED. Remaining chains are discarded and their DMA is fenced |

| Automatic transition | Effect |
| --- | --- |
| RUN, bad ring content | ERROR with Q_ERR |
| STOPPING or ABORTING, Q_INFLIGHT = 0 | Waiting notification handled by [COA-05](host-interface.md#notification-coalescing), then HALTED. If nothing is in flight at the command itself, this happens at the same moment, as a second change (QUE-01) |

- **QUE-01** Every state change and host-enable change sets the queue's pending bit.
- **QUE-02** An illegal command changes nothing and sets ERR_STICKY bit 0.
- **QUE-03** After entering RUN a queue reads the available index before its first fetch. A TX or control queue does so at once. A doorbell in any other state needs no memory, and an RX queue never needs one.
- **QUE-04** After FORCE, a late DMA completion writes no guest memory and changes no counter. A fenced operation ends by its own latency: it waits for no other operation, and none waits for it.
- **QUE-05** RESET_DONE is accepted only if RESET_REQ is set and every queue is DISABLED. It clears RESET_REQ.
- **QUE-06** While RESET_REQ is set no queue looks at its ring, whatever its state. So none fetches, and none enters ERROR.
- **QUE-07** When a queue becomes HALTED after ABORT or FORCE, its next index goes back to the oldest discarded chain. So after RESUME all of them are fetched again, in the same order. ABORT and FORCE of the control queue also empty the command slot.
- **QUE-08** Discarding a chain cancels its packet and releases the settings generation that the packet held.
- **QUE-09** ABORT discards at once every chain without an unfinished DMA operation whose frame is not on the wire. The other chains are discarded one by one, each when its last operation has ended or its frame has left.

In ABORTING an operation that ends has its effect, except **element** and **index**. So
the bytes of a frame or a status byte can still reach guest memory. A command whose read
ends then does not fill the slot. No operation starts in ABORTING, whatever ends: **data**,
**status** or a frame on the wire. If the element of a chain is visible already but its
index is not, the chain counts as discarded.

A frame that has begun to leave always leaves completely. If its chain is discarded, it
counts as TX_DISCARD and not as sent. FORCE does not wait for it.

QUE-07 keeps the guest alive. Linux waits for a control command without a time
limit, and a buffer that never comes back would be lost to it until the next
device reset. Chains are returned in order, so every chain behind the oldest
discarded one is discarded too. Running a command twice is safe by CTL-04. A
TX frame that has left before its chain was discarded leaves a second time, which
a network has to tolerate. It counts once as TX_DISCARD and once as sent, and takes
tokens each time. A discarded received frame stays lost. Its buffer takes a later
one, and old bytes can stay behind the new length. A chain whose DMA sticks each
time holds up its queue, and each round is one more recovery.

| ERR_STICKY bit | Set by |
| ---: | --- |
| 0 | Illegal queue command |
| 1 | Settings write, DEFAULTS or COMMIT without an open transaction, BEGIN inside one, or BEGIN refused by TBL-03 |
| 2 | RESET_DONE refused |
| 3 | CC_DONE for an empty slot or a wrong number |
| 4 | MB_DONE without a request |

## Settings bank

Two banks exist. Packets use the *active* bank. Firmware edits the *shadow*.

| Offset | Name | Meaning |
| --- | --- | --- |
| `0x100` | TBL_CTL (W) | 1 BEGIN: copy active to shadow, open a transaction. 2 COMMIT: swap, TBL_GEN + 1, close it. 3 DEFAULTS: fill the shadow with the [reset values](host-interface.md#reset). The MAC address in the shadow stays as it is |
| `0x104` | TBL_GEN (R) | Active generation, modulo 2^32. Power-on 0 |
| `0x108` | TBL_OLDEST (R) | Oldest generation held by a received packet, or TBL_GEN if none |

For wrap tests the device model can preset TIME_US, TBL_GEN, CC_SEQ, EVT_HEAD and
the ring indices at power-on.

A packet holds its generation from the start of classification until it is
dropped or its chain ends. The window shows the shadow while a transaction is open
and the active bank otherwise. Offsets are relative to `0x40001000`.

| Offset | Content |
| --- | --- |
| `0x000` | RX_MODE: bit 0 promiscuous, 1 all-multicast, 2 unicast overflow, 3 multicast overflow |
| `0x004` | PAIRS |
| `0x008`, `0x00C` | MAC bytes 0–3 (byte 0 lowest), bytes 4–5 |
| `0x010`, `0x014` | Unicast and multicast entry counts |
| `0x018` | RSS: bit 0 on, 15:8 mask, 31:16 unclassified queue pair |
| `0x01C` | RSS hash types |
| `0x020`–`0x047` | RSS key |
| `0x060`–`0x09F` | Coalescing for virtqueue `q` < 2`P` at `0x060 + 8q`: packets, microseconds |
| `0x100`–`0x17F` | RSS table, one byte per entry |
| `0x200`–`0x3FF` | VLAN bitmap, identifier `v` at word `v/32`, bit `v%32` |
| `0x400`–`0x47F` | Unicast entries, 8 bytes each: bytes 0–3, bytes 4–5 |
| `0x480`–`0x57F` | Multicast entries, same form |

Every listed word can be read and written. Filter entries exist up to the size in
HW_CAPS, and coalescing words up to 2`P`. The rest of the window is unlisted. Byte
arrays start at the lowest address, with byte 0 lowest in its word. Where the table
names single bits or bytes of a word, the others are reserved. A word that it names
as a whole, such as PAIRS, a count or the RSS hash types, keeps all 32 bits.

Some words have no meaning at times: filter entries at or above the count, table
entries above the mask, and all RSS fields while RSS is off. They are no settings.
Firmware may leave anything there, and two banks that differ only there are equal.
The device stores a value that no command allows, such as pair count 0 or an unknown
hash type, without complaint.

A refused write changes only ERR_STICKY. This holds for a settings write, DEFAULTS
or COMMIT without a transaction, and for a refused BEGIN. An open transaction stays
open with its shadow. Reads of the window are always legal.

- **TBL-01** COMMIT takes effect at one instant for all fields, including the configuration space MAC.
- **TBL-02** The hardware re-evaluates waiting notifications at COMMIT.
- **TBL-03** BEGIN is refused unless TBL_OLDEST equals TBL_GEN.
- **TBL-04** Firmware leaves no transaction open at the end of a pass.

Only COMMIT can make TBL_OLDEST differ from TBL_GEN. If no packet holds a generation,
the two stay equal over a COMMIT, and TABLE is not set. Otherwise it is set at the
COMMIT and again when the last old packet ends.

TBL-03 protects packets that still use the previous bank, which becomes the next
shadow. Without it a restart after COMMIT could edit settings in use.

## Control command window

The window holds the first 4,096 bytes of the command in the slot, byte 0 lowest in
the first word. It does not change while the slot is full. Bytes behind the command
and the window of an empty slot can be read and have no defined value.

## Counters

| Offset | Name | Access | Meaning |
| --- | --- | --- | --- |
| `0x500` | COUNTER_BASE | R | Counter 0. Counter `k` is at `0x500 + 4·k`. All count modulo 2^32 |

| k | Counter | k | Counter |
| ---: | --- | ---: | --- |
| 0 | RX received | 8 | RX BUFFER_SIZE |
| 1 | RX delivered | 9 | RX DISCARD |
| 2 | RX LENGTH | 10 | RX RING_ERROR |
| 3 | RX LINK | 11 | TX fetched |
| 4 | RX MODE | 12 | TX sent |
| 5 | RX VLAN | 13 | TX_LENGTH |
| 6 | RX QUEUE | 14 | TX_LINK |
| 7 | RX NO_BUFFER | 15 | TX_DISCARD |

## Retained RAM

A 32-bit write is atomic. Contents survive a CPU restart. After power loss they
are seeded random data.

## Races

The interface permits these overlaps. Each order of the two events has one required
outcome. Events at the same time come in the order of
[BEH-01](behavior.md#time-and-order).

| # | Overlap | If this comes first | If the other comes first |
| --- | --- | --- | --- |
| R1 | Host reset while DMA is in flight | The operation ends before ABORT: the queue goes on as in RUN, but fetches nothing. The chain is returned and notified, as COA-01 and COA-02 say for RUN | ABORT before the end: the bytes of the operation may still reach guest memory, the chain is discarded. Either way RELEASE of every queue follows, then the defaults, then RESET_DONE |
| R2 | FORCE at the [deadline](firmware.md#queue-reconciler) and the end of a slow DMA operation | The operation ends: the queue is HALTED without FORCE. If the end falls between the read of Q_STATE and FORCE, it is R13 | FORCE: HALTED at once. The late end changes nothing |
| R3 | A new chain with its doorbell, and STOP | The chain is fetched before STOP: it is finished and returned. If no place or no tokens were left for it, it counts as not fetched | STOP: the chain is served after RESUME, by QUE-03 and without a new doorbell |
| R4 | The end of a fenced operation, and a new START or RESUME of the same ring | The end: it changes nothing | START or RESUME: the late end still changes no byte, no index, no counter, no age and no state of the new use |
| R5 | Coalescing timer, and STOP or ABORT | The timer: one notification then. HALTED sends another one only if a chain was used in between | STOP or ABORT: nothing when the timer is due. One notification with HALTED for all chains that wait. None if a device reset is requested |
| R6 | Host reset while a control command is pending | CC_DONE before the ABORT of the control queue: the write is accepted. The status byte may become visible, a used entry only before ABORT | ABORT: it empties the slot. The firmware drops the command by CCX-03, without COMMIT and without CC_DONE. Either way the settings are the reset values at RESET_DONE |
| R7 | CPU restart and CC_DONE | CC_DONE: the slot is empty and nothing runs again | The restart: the slot stays full and the command runs again |
| R8 | CPU restart and COMMIT | COMMIT: R9 | The restart: DEV-03 discards the transaction, and the active settings are unchanged |
| R9 | CPU restart between COMMIT and CC_DONE | The command runs again and commits equal settings. One status byte | |
| R10 | Host reset while a queue is STOPPING | The queue becomes HALTED before ABORT: RELEASE. If this falls between read and command, it is R13 | ABORT: ABORTING, whose deadline starts when the firmware first reads it. A queue that is ABORTING already gets no second ABORT and keeps its deadline. HALTED gets RELEASE |
| R11 | Host reset, and START or RESUME | The command: accepted. A TX or control queue looks at its ring at once, by QUE-03, and fetches what waits there. From the reset on it fetches nothing, by QUE-06, and gets ABORT | The reset: the command is illegal, because DRIVER_OK is clear |
| R12 | A change of a level, and the clear of its bit with the read behind it | The change comes before the clear: one pass | Between clear and read: the pass acts on the new level, the bit is set again, and one extra pass finds nothing to do. After the read: the next pass acts on it |
| R13 | A change of the queue state or its host-enable, and a command | The command: it applies to the state that was read | The change: a command that is illegal in the new state has no effect, and the next pass reads the new state. A command that is still legal, such as STOP after RUN has become ERROR, applies. After a refused FORCE the same pass already reads HALTED, by QRC-06 |
| R14 | The host enables a queue again while it is STOPPING or ABORTING, and HALTED | The enable: no command until the queue is HALTED, then RESUME. The deadlines go on | HALTED: RESUME after the enable |
| R15 | The end of the classification of a frame, and the queue leaving RUN or RESET_REQ | The end: the frame fetches its chain and has a delivery in flight | The change: QUEUE counts, and no chain is fetched |
| R16 | A doorbell, and START or RESUME | The doorbell: it reads nothing, and the start finds the chain by QUE-03 | The start: the doorbell finds the chain. Either way it is fetched once |

R11 and R13 make ERR_STICKY bit 0 possible in correct operation. The firmware
clears it, writes a trace record and requests an [early
sweep](firmware.md#sweep). The other bits mean a firmware defect and raise a
MISUSE event. The device model records for each illegal command whether R11 or
R13 explains it. An unexplained one fails the test. An explained command was legal by what
the firmware read last in Q_STATE and Q_HOST of this queue and in HOST_STATE. It is R11 if
RESET_REQ has been raised since that read of HOST_STATE, and otherwise R13.
