# Witnesses

Each row is a directed test (L3 unless marked) with literal input and expected
observations at the device interface. The last column is a legal or harmless
neighbor that must pass with the same checks active. Checks and levels are in
[trace.csv](trace.csv). The method is in the [plan](plan.md).

## Conventions

- Times are in µs from the event marked t0. `ms` is written out. Numbers with `0x` are hexadecimal.
- Setup S, unless a row differs: primary profile, all features negotiated, link up, every queue in RUN, 256 receive chains of 1,530 writable bytes per RX queue, DMA latency 1 µs, no filter except broadcast.
- D = `02:4e:49:43:00:01`, the factory address. A = `02:11:22:33:44:55`.
- `[x → y]` means that the test scheduler applies the event between firmware access x and access y.
- *Stuck* means that a DMA transfer never finishes. *Released at t* means that it finishes at t.
- *Unchanged* means that a full read of the active bank, the policy and all queue states equals the state before.
- *Set* is C for core or E for extended, as defined in the [plan](plan.md#core-and-extended-sets).
- *Stage* is the [stage](../plan.md) in which the row first runs. A core row stays part of every later gate.
- (S) also runs in the small profile. (R) also runs in the RV32 build, from stage 7 on. W-LOP-05 already runs in the follow-up of stage 2. (L1), (L2) name another level.
- A deadline of 20 ms is checked with a tolerance of 100 µs on both sides, as the [reconciler](../spec/firmware.md#queue-reconciler) allows. "Not before 20 ms" therefore means not before 19.9 ms. Bounds such as "before 60 ms" have no tolerance.
- Before stage 3 there are no rings. A command is written to the slot, its result is the CC_DONE value, and a frame is judged by the classifier result: drop reason or queue pair.
- *After a clear start* means that the start sequence and its eight passes are over, nothing is pending and no sweep has run.
- In stage 1 the TABLE level is set by injection. In stage 2 a frame whose classification takes time can hold a generation too. An injected pending bit stands for a level that changed and changed back.
- "No event" means that the asynchronous event ring gets no entry. Before stage 4 nothing writes that ring, and the check runs again from stage 4 on.

RSS vectors, [Microsoft example key](../spec/host-interface.md#rss_config), `T`
= 128, table entry `i` = `i mod 4`, 4 pairs. This is also the fixed key without
RSS:

| Flow | Tuple | Hash with ports | Index, pair, virtqueue | Address-only hash | Index, pair, virtqueue |
| --- | --- | --- | --- | --- | --- |
| F1 | 66.9.149.187:2794 to 161.142.100.80:1766 | `0x51ccc178` | 120, 0, 0 | `0x323e8fc2` | 66, 2, 4 |
| F2 | 199.92.111.2:14230 to 65.69.140.83:4739 | `0xc626b0ea` | 106, 2, 4 | `0xd718262a` | 42, 2, 4 |
| F3 | 38.27.205.30:48228 to 209.142.163.6:2217 | `0xafc7327f` | 127, 3, 6 | `0x82989176` | 118, 2, 4 |
| F4 | 153.39.163.191:44251 to 202.188.127.2:1303 | `0x10e828a2` | 34, 2, 4 | `0x5d1809c5` | 69, 1, 2 |
| F6 | 3ffe:2501:200:1fff::7 port 2794 to 3ffe:2501:200:3::1 port 1766 | `0x40207d3d` | 61, 1, 2 | `0x2cc18cd5` | 85, 1, 2 |

F1 with source and destination exchanged gives `0xfde799b2`, index 50, pair 2. A
model that swaps the order is therefore visible.

## Rings

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-RNG-01 | C | 3 | RNG-01, RNG-10 | TX, next_fetch 65,535. Host writes `avail_idx` = 255, so pending = 256 | 256 chains fetched and returned. No error | `avail_idx` = 256: pending 257. ERROR, cause 1, nothing fetched |
| W-RNG-02 | E | 3 | RNG-01, RNG-10 | TX and control, next_fetch 0. `avail_idx` = 257 (S: ring 8, `avail_idx` = 9) | ERROR, cause 1. Used index unchanged | 256 (S: 8) is served completely |
| W-RNG-03 | C | 3 | RNG-01, RNG-02 | Used index 65,535, one chain completes | Element in slot 255, then index 0 | Used index 65,534: slot 254, then 65,535 |
| W-RNG-04 | E | 3 | RNG-02 | DMA of the element takes 200, of the index 1 | The index becomes visible no earlier than the element, both at 200 | Two queues: writes of different queues may interleave |
| W-RNG-05 | E | 3 | RNG-03, COA-01 | Coalescing 0, 0. Host sets `avail.flags` = 1 `[index visible → flags read]` | No notification. `used.flags` stays 0 | Flags set after the read: one notification |
| W-RNG-06 | C | 3 | RNG-04, RNG-05 | RX frame of 64 bytes into a buffer filled with `0xFF` | Used length 76. Header is ten bytes `00`, then `01 00`. Bytes 76 to 1,529 stay `0xFF` | Same chain split 1 + 11 + 5 + 1,513: same bytes and length |
| W-RNG-07 | C | 3 | RNG-04 | Frame 64, writable 75 | BUFFER_SIZE +1, used length 0, chain returned | Writable 76: delivered, length 76 |
| W-RNG-08 | E | 3 | RNG-11 | Head 256. Second case: `next` = 256 | ERROR, cause 2 | Head 255 and `next` = 255 are served |
| W-RNG-09 | E | 3 | RNG-12 | Descriptors 0 → 1 → 0, NEXT set in both | ERROR, cause 3, after at most 257 descriptor reads | One chain of all 256 descriptors, 26 of 1 byte and 230 of 0 bytes: sent as a 14-byte frame |
| W-RNG-10 | E | 3 | RNG-13 | Region `0x0` to `0x0FFFFFFF`. Address `0x0FFFFFF0`, length 17 | ERROR, cause 4 | Length 16 is served |
| W-RNG-11 | C | 3 | RNG-13, SYS-07 | Address `0xFFFFFFFFFFFFFFF0`, length 32. A 64-bit sum wraps to `0x10` | ERROR, cause 4, no access at `0x0` to `0x10` | Address `0x0`, length 32 is served |
| W-RNG-12 | E | 3 | RNG-13 | Regions `0x0` to `0xFFFF` and `0x10000` to `0x1FFFF`. Buffer `0xFFF0`, length 32 | ERROR, cause 4. One region must hold the buffer | Two descriptors of 16 bytes, one on each side |
| W-RNG-13 | E | 3 | RNG-14 | INDIRECT on a descriptor of a valid table | ERROR, cause 5 | Same descriptor without the flag |
| W-RNG-14 | E | 3 | RNG-15 | Readable 26, writable 1, readable 1 | ERROR, cause 6 | Readable 26, readable 1, writable 1 |
| W-RNG-15 | E | 3 | RNG-16, BEH-04 | TX chain with 11 readable bytes | ERROR, cause 7 | 12 bytes: frame of 0 bytes, TX_LENGTH +1, returned |
| W-RNG-16 | E | 3 | RNG-16, CTL-01 | Control chain: 1 readable and 1 writable. Then 2 readable and 0 writable | ERROR, cause 7 for each. CC_STATE stays empty | Bytes `03 00` and 1 writable: status ERR |
| W-RNG-17 | E | 3 | RNG-16 | RX chain with one writable descriptor of 0 bytes | ERROR, cause 7 | 1 writable byte: BUFFER_SIZE, chain returned |
| W-RNG-18 | C | 3 | RNG-11 to RNG-16 | (a) Descriptor 0 INDIRECT, descriptor 1 with `next` = 256. (b) INDIRECT and `next` = 256 in descriptor 0. (c) 11 readable bytes, INDIRECT in descriptor 2. (d) Pending 257 with head 256. (e) `next` = 256 and a buffer outside guest memory in descriptor 0 | Causes 5, 2, 5, 1, 2. The first bad descriptor decides, then its lowest code. The minimum length is checked last | (a) with a good descriptor 0: cause 2. (e) with `next` = 1: cause 4 |
| W-RNG-19 | E | 3 | RNG-10 to RNG-16, SYS-06 | TX: chains 0 to 2 valid with latency 200, chain 3 has cause 2, chain 4 valid | ERROR. Used index +3. Chains 3 and 4 never fetched, also after the host repairs chain 3 | Chain 3 valid: used index +5 |
| W-RNG-20 | C | 3 | BEH-04, DEV-08 | TX frames 13, 14, 1,518, 1,519 bytes, link up | TX_LENGTH +2, sent +2, fetched +4, used +4 with length 0, Q_BYTES +1,532 | Link down: TX_LENGTH +2, TX_LINK +2, Q_BYTES +1,532 |
| W-RNG-21 | E | 3 | BEH-04, DEV-08 | TX frame of 5,000 bytes with Q_BURST 3,036 and an empty bucket, at rate 9,765 and at rate 0 | TX_LENGTH at once, no token used, Q_BYTES unchanged. At rate 9,765 the next 1,518-byte frame leaves when the bucket allows | 1,518 bytes in the same place waits, at rate 0 without end |
| W-RNG-22 | C | 3 | RNG-06 | 1,000 random operations, then read `used.flags` of all rings after each device write | 0 each time | None: the value has no legal alternative |
| W-RNG-23 | E | 3 | DEV-07 | 9 TX chains with latency 200 at a rate that allows all (L2, S) | 8 in flight (S: 2), the next only after a used index. 256 posted RX chains and no frame: Q_INFLIGHT 0, Q_AGE_US 0, no queue command in 1 s | Two control commands posted: one in flight |
| W-RNG-24 | E | 3 | DEV-08 | START with Q_RATE 9,765 and burst 3,036, three frames of 1,518 (L2) | Two leave at once. The third leaves 1,243.6 later, Q_THROTTLED reads 1 meanwhile, also directly after a clear | Two frames: the flag stays 0 |
| W-RNG-25 | C | 3 | DEV-09 | All four Q_RATE = `C`, each queue holds 4 ready frames of 1,518 (L2) | 1.215 per frame on the wire, because a frame takes whole nanoseconds. Order of queues 1, 3, 5, 7, repeated | One queue ready: back to back |
| W-RNG-26 | E | 3 | RNG-01, SYS-06 | START with configured base 65,530, used index in the ring 65,530, 8 chains | Fetch from slot 250. Used index ends at 2 | A used index of 500 in the ring: next element in slot 244, index 501 |
| W-RNG-27 | E | 3 | RNG-13, RNG-12 | TX chain with a descriptor of address `0xFFFFFFFFFFFFFFFF` and length 0 between valid ones | Sent. The address is not checked, the descriptor counts for the chain limit | Same address with length 1: ERROR, cause 4 |
| W-RNG-28 | C | 3 | RNG-10, DEV-07, BEH-03 | RX ring with pending 257 and no frame for 1 s. Then two frames select the queue | RUN for 1 s. First frame: RING_ERROR +1, ERROR with cause 1. Second frame: QUEUE +1 | Pending 256: both delivered |
| W-RNG-29 | E | 3 | DEV-08 | Bucket full at depth 1,250,000. Q_BURST set to 3,036 at rate 9,765, then three frames of 1,518 (L2) | Two leave at once, the third 1,243.6 later | Depth unchanged: three leave at once |
| W-RNG-30 | E | 3 | RNG-04, CTL-01 | Control chain with 3 writable bytes that hold `ff ff ff`, status OK | `00 ff ff`, used length 1 | 1 writable byte: `00`, used length 1 |
| W-RNG-31 | E | 3 | DEV-08 | TX queue HALTED with an empty bucket and Q_THROTTLED 1, three frames of 1,518 waiting, rate 9,765. RESUME (L2) | Q_THROTTLED reads 0 until the third frame waits. Two frames leave at once | START after RELEASE: the same |
| W-RNG-32 | E | 3 | BEH-04, DEV-08 | 1,518-byte frame waits at the limiter with the link up. The link goes down before the frame is released | Tokens used, TX_LINK +1, chain returned. The state at the wire decides | Link down while waiting and up before the release: sent +1 |
| W-RNG-33 | C | 3 | DEV-07, VHU-04 | TX, three frames of 100 bytes. DMA of the first takes 200, of the others 1. STOP after the third fetch | Used ring lists heads 1, 2, 3 in this order. The wire sends 1, 2, 3. HALTED after the first finishes. Next index = base + 3 | All latencies 1: same order, earlier |
| W-RNG-34 | C | 3 | DEV-10, DEV-12, RNG-02 | Two RX frames of 64 bytes, classification ends at 0. The element of the first takes 200, every other operation 1 (L2) | Both used indices become visible at 201, 1 before 2. No byte of the used ring changes before. Q_INFLIGHT 2, then 0 | Every operation 1: both at 2 |
| W-RNG-35 | E | 3 | DEV-11, RNG-11 | 8 TX chains in flight, chain 9 has head 256, doorbell | RUN until the first chain ends. Then ERROR with cause 2, and used index +8 | 7 in flight: ERROR at the doorbell |

## Control commands

Bytes after `class cmd` are little-endian. `len` includes these two bytes.

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-CTL-01 | C | 2 | CTL-10, CTL-04 | `01 00 01 00 00 00 02 11 22 33 44 55 02 00 00 00 33 33 00 00 00 01 01 00 5e 00 00 01` (R) | OK. Unicast 1, multicast 2, both overflow bits 0. A second execution leaves the same bank | len 27 and len 29: ERR, bank unchanged |
| W-CTL-02 | E | 2 | CTL-18, CTL-01, SYS-07 | Same bytes, first count `56 55 55 55`: 6 × count = 4 modulo 2^32 (R) | ERR, unchanged | `01 00 00 00` |
| W-CTL-03 | C | 2 | CTL-18, CTL-01 | Same bytes, second count `02 00 00 80`. 32-bit length = 26 = the real data length (R) | ERR, unchanged | `02 00 00 00` |
| W-CTL-04 | E | 2 | CTL-18, CTL-01 | Same bytes, first count `01 00 00 80`. 32-bit length = 26 and the second count is still found at data offset 10 (R) | ERR, unchanged | `01 00 00 00` |
| W-CTL-05 | E | 2 | CTL-10, CTL-11, CTL-12 | nu 16, nm 32, len 298. S: nu 2, nm 2, len 34 | Both lists stored, both overflow bits 0 | nu 17, nm 32: unicast count 0, overflow bit 2 set, 32 multicast entries stored |
| W-CTL-06 | C | 2 | CTL-11, CTL-12 | nu 0, nm 33, len 208 | OK. Multicast count 0, bit 3 set, bit 2 clear. An unlisted unicast frame drops with MODE | nm 32: bit 3 clear |
| W-CTL-07 | C | 2 | CTL-11, CCX-01 | nu 50, 51, 52, each with nm 32. The second count starts at window byte 306, 312, 318 | 32 correct multicast entries. No window word read twice, although nu 50 shares word 77 between count and entry | nu 16, second count at byte 102 |
| W-CTL-08 | C | 2 | CTL-13, CTL-11 | nu 681, nm 0: len is exactly 4,096, TRUNCATED clear | OK. Bit 2 set, bit 3 clear | nu 682: len 4,102, TRUNCATED set. OK, bits 2 and 3 set. The same with counts that do not fit the length: OK |
| W-CTL-09 | E | 2 | CTL-13, CTL-01 | VLAN_ADD padded to 4,097 bytes | ERR, unchanged | VLAN_ADD of 4 bytes |
| W-CTL-10 | E | 2 | CTL-01, CTL-04 | PROMISC values 0, 1, 2, 255. Data length 0 and 2 | OK, OK, ERR, ERR. ERR, ERR | ALLMULTI with the same list |
| W-CTL-11 | E | 2 | CTL-15, CTL-04 | VLAN_ADD 0, 33, 4,095. ADD 33 again. DEL 34 | All OK. Words 0, 1 and 127 hold bits 0, 1 and 31 | 4,096 and 65,535: ERR, bitmap unchanged |
| W-CTL-12 | E | 2 | CTL-14, CTL-01, TBL-01 | MAC_ADDR_SET A. Host reads `mac` between every pair of accesses | D before COMMIT, A after it, never mixed. A is visible before CC_DONE | `01:00:5e:00:00:01`: ERR, D stays |
| W-CTL-13 | E | 2 | CTL-16, CTL-01 | VQ_PAIRS_SET 1, `P`, 0, `P` + 1, 256 | OK, OK, ERR, ERR, ERR | 2 |
| W-CTL-14 | E | 2 | CTL-20, CTL-01 | RSS_CONFIG, `T` = 128, len 309 (R) | OK. Bank holds mask 127, key, table, types, pairs | len 308 and 310: ERR |
| W-CTL-15 | E | 2 | CTL-20, CTL-01, CTL-18 | Mask 0, 1, 63, 127 with matching length | OK. Mask 0 sends every hash to entry 0 | Mask 2, 128, 255 and 65,535: ERR. For 65,535, mask + 1 is 0 in 16 bits |
| W-CTL-16 | C | 2 | CTL-20, CTL-01 | Linux case after `ethtool -L`: `P` 4, pairs 4, RSS_CONFIG with `max_tx_vq` 2 and entries 0 to 3 | OK, RSS on, pairs still 4. F3 reaches virtqueue 6 | Pairs 1 and the same command: OK, pairs still 1, F3 reaches virtqueue 6. One entry 4 at index 127: ERR |
| W-CTL-17 | C | 2 | CTL-20, CTL-01 | One bad field at a time: types `0x40`, `0x100` and `0x80000000`, unclassified = `P`, `max_tx_vq` 0 and `P` + 1, key length 39 and 41 with matching bytes | ERR eight times, unchanged | Types `0x3F`, unclassified = `P` − 1, `max_tx_vq` 1 |
| W-CTL-18 | E | 2 | CTL-16, RXC-01 | RSS on with every table entry 1 and 4 pairs. F3 goes to virtqueue 2. Then VQ_PAIRS_SET 4 | RSS bit 0. F3 goes to virtqueue 6 | VQ_PAIRS_SET 5: ERR, F3 still goes to virtqueue 2 |
| W-CTL-19 | C | 2 | CTL-21, CTL-22 | F1, F2, F3, F6 as TCP with the table above (L2 too) | Virtqueues 0, 4, 6, 2 | F1 exchanged: virtqueue 4 |
| W-CTL-20 | E | 2 | CTL-22, CTL-23 | F3 and F4 as TCP. Types `0x02`, then `0x01`, then 0 with unclassified 3 | F3: 6, 4, 6. F4: 4, 2, 6 | F4 as UDP with types `0x02`: virtqueue 6 |
| W-CTL-21 | E | 2 | CTL-22, CTL-23 | F3 as UDP, types `0x3F` | Hash `0xafc7327f`, virtqueue 6 | Types `0x3B` (no UDPv4): address hash, virtqueue 4 |
| W-CTL-22 | C | 2 | HIF-02, CTL-01 | Clear CTRL_RX, CTRL_VLAN, CTRL_MAC_ADDR, NOTF_COAL and RSS, one per run, and send their commands from the feature table. VQ_PAIRS_SET without MQ only as a unit test, because HIF-03 starts no queue then | ERR, unchanged, for each of the 10 commands | Bit negotiated: OK |
| W-CTL-23 | E | 2 | CTL-01 | Codes 0/2, 1/2, 2/2, 3/0, 4/2, 6/2, 255/255, each with 0 and 8 data bytes | ERR, unchanged | 6/1 with 8 data bytes |
| W-CTL-24 | E | 3 | CTL-04, RNG-12, RNG-04 | The 309-byte command over 1, 6 and 255 readable descriptors, status in its own descriptor | Same bank and status. The last form uses all 256 descriptors | Zero-length descriptors between the parts |
| W-CTL-25 | E | 2 | COA-04, CTL-01 | COAL_RX_SET 7, 90, len 10 | OK. All RX pairs of words are 7, 90. All TX words unchanged | len 9 and 11: ERR |
| W-CTL-26 | E | 2 | CTL-04, SYS-02 | Every command of the table twice in a row | Equal status, bank equal after the first and the second | An ERR command between two OK commands |
| W-CTL-27 | E | 2 | RXC-01, CTL-22 | RSS off, pairs 4, 3, 2, 1. Flows F1, F2, F3, F4, F6 | Pairs 0 2 3 2 1, then 1 1 2 0 0, then 0 0 1 0 1, then 0 | RSS on with another key: the RSS_CONFIG key decides. After VQ_PAIRS_SET the fixed key again |
| W-CTL-28 | E | 2 | CTL-24, RXC-01 | F3 as TCP with RSS on, types `0x3F`: (a) one 802.1Q tag, (b) IPv4 header of 24 bytes, (c) first fragment, (d) later fragment, (e) IP packet that ends after 2 bytes of the TCP header (L2) | (a), (b): `0xafc7327f`, virtqueue 6. (c), (d), (e): `0x82989176`, virtqueue 4 | Complete, untagged F3: virtqueue 6 |
| W-CTL-29 | C | 2 | CTL-24, CTL-23 | F6 with a hop-by-hop header before TCP, table entry `i` = `i` div 32 (L2) | `0x2cc18cd5`, index 85, pair 2 | Without the extension header: index 61, pair 1 |
| W-CTL-30 | E | 2 | RXC-01 | RSS off, 4 pairs: ARP frame and an IPv4 frame of protocol 1 between the addresses of F3 | Pair 0 and pair 2 | RSS on, types `0x3F`: unclassified queue and index 118 |
| W-CTL-31 | E | 2 | CTL-13, HIF-02 | Both lists hold 2 entries. MAC_TABLE_SET with len 4,102 | OK. Both counts 0, both overflow bits 1 | CTRL_RX not negotiated: ERR, lists unchanged |
| W-CTL-32 | E | 2 | CTL-01 | Data one byte too short and one too long: MAC_ADDR_SET 5 and 7, VLAN_ADD, VLAN_DEL and VQ_PAIRS_SET 1 and 3, COAL_TX_SET 7 and 9 bytes | ERR, unchanged | The same with the right length: OK |
| W-CTL-33 | E | 2 | CTL-01, CTL-20 | 16-bit fields whose low byte alone is legal: VLAN_ADD and VLAN_DEL `0x1005`, VQ_PAIRS_SET `0x0101`, and in RSS_CONFIG entry 127 `0x0100`, unclassified `0x0100`, `max_tx_vq` `0x0101`, mask `0x0100` | ERR seven times, unchanged | `0x0005`, 1, entry 0, unclassified 0, `max_tx_vq` 1, mask 0 |
| W-CTL-34 | E | 2 | CTL-01, CTL-18, SYS-07 | MAC_TABLE_SET that is longer than the copy and has a wrong length: nu 51, nm 0 with len 315 and 317. nu 52, nm 32 with len 513 and 515. len 4,096 with nu 682 and with nu `0xFFFFFFFF` | ERR, unchanged. No access outside the window | len 316 and 514: OK |
| W-CTL-35 | E | 2 | CTL-10, CTL-11, CTL-12, CTL-01 | All four bits of RX_MODE set. Then PROMISC 0, ALLMULTI 0, MAC_TABLE_SET with nu 0 and nm 33, MAC_TABLE_SET with nu 0 and nm 0 | RX_MODE `0xF`, `0xE`, `0xC`, `0x8`, `0x0` | PROMISC 1 from there: `0x1` |
| W-CTL-36 | E | 2 | CTL-22, CTL-23 | Each of the six hash types alone. F3 and F6 as TCP, as UDP and with protocol 1 (L2) | The ports are hashed for the TCP or UDP type of the version only, the addresses for the IP type of the version. All others go to the unclassified queue | All six types: ports for TCP and UDP, addresses for protocol 1 |
| W-CTL-37 | E | 2 | CTL-24, RXC-01 | F3 and F6 with one field of the IP header at each side of its limit: version, header length, total or payload length, length of the frame, flags, a second tag (L2) | The type of the [table](../spec/host-interface.md#receive-classification) | The other side of each limit |
| W-CTL-38 | E | 2 | CCX-04, CTL-04 | CC_SEQ preset to `0xFFFF` and to `0xFFFFFFFF`. VLAN_ADD 5, then an ERR command | Numbers `0x10000`, `0x10001` and 0, 1. CC_DONE `0x00000000`, then `0x00010001` | Preset 0: CC_DONE `0x00000001`, `0x00010002` |
| W-CTL-39 | E | 2 | CTL-15, CTL-01 | Filter {32, 33, 34, 65}. VLAN_DEL 33. VLAN_DEL 4,096 | OK: words 1 and 2 are `0x5` and `0x2`. ERR, unchanged | VLAN_ADD 33: word 1 is `0x7` |
| W-CTL-40 | E | 2 | COA-04 | 1 active pair. COAL_TX_SET `0x01020304`, `0xFFFFFFFF`, then COAL_RX_SET `0x05060708`, `0x80000001` | All TX pairs of words, then all RX pairs of words, have these values. The others are unchanged | 0, 0: all words 0 |
| W-CTL-41 | E | 2 | RXC-01, CTL-10 | Frames whose destination differs from D, from broadcast, from the first and from the last entry of each full list in one byte, for each of the six bytes. A multicast address in the unicast list, and the opposite | MODE for each | The addresses themselves: delivered |

## Settings and classification

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-SET-01 | C | 2 | CTL-03, RXC-02, TBL-01 | Unicast list {A} is replaced by {B} and VLAN 5 stays. Frames to A and B arrive 0.1 before and 0.1 after COMMIT | Before: A delivered, B dropped by MODE. After: the opposite. No frame sees an empty list | Same list written again: A delivered twice |
| W-SET-02 | E | 2 | BEH-01, RXC-02 | A frame arrives at the same timestamp as the COMMIT access | The firmware pass is earlier. The frame uses the new bank | Arrival one step earlier: old bank |
| W-SET-03 | C | 3 | CTL-02, CCX-02, DEV-04 | A frame holds generation g with 200 latency. PROMISC 0 commits at t0 | TBL_OLDEST = g and no CC_DONE until the delivery. A LINK event is served meanwhile. Then one CC_DONE | No frame held: CC_DONE after the first equal read |
| W-SET-04 | C | 3 | CTL-02, CCX-04 | Continuous frames, 5 apart, latency 200. One command | New frames hold g + 1. Completion after the last frame of g, within 10 ms | Same without traffic |
| W-SET-05 | C | 3 | CTL-17, CTL-16, RXC-01 | RSS on, 4 pairs, F3 in delivery to virtqueue 6 with latency 200. VQ_PAIRS_SET 2 | Status visible after the delivery. No later write to buffers of virtqueues 4 and 6. A later F3 goes to pair 1 | VQ_PAIRS_SET 4: status after the delivery, traffic to 6 continues |
| W-SET-06 | E | 3 | CTL-20, CTL-17, CCX-06 | Same frame in delivery. RSS_CONFIG with all entries 0 | Status after the delivery. Frames that start later go to virtqueue 0 | VQ_PAIRS_SET 2, then RSS_CONFIG with entries 0 to 3: OK, pairs still 2, F3 goes to virtqueue 6 |
| W-SET-07 | C | 3 | CTL-02, CTL-17, TBL-01 | TBL_GEN preset to `0xFFFFFFFF`. F3 held for virtqueue 6, then VQ_PAIRS_SET 1 | TBL_GEN 0, TBL_OLDEST `0xFFFFFFFF`, no CC_DONE until the frame ends | Preset 6: 7 and 6 |
| W-SET-08 | E | 3 | TBL-02, COA-03 | See W-COA-04 | Re-evaluation at the COMMIT access, not at the next chain | A COMMIT that changes only the VLAN filter sends nothing |
| W-SET-09 | E | 2 | TBL-01, DEV-04 | Settings write without BEGIN. COMMIT without BEGIN. BEGIN twice (L2) | ERR_STICKY bit 1, bank and TBL_GEN unchanged, FATAL set | BEGIN, write, COMMIT: bit 1 stays 0 |
| W-SET-17 | C | 4 | TBL-03, SYS-02 | A frame holds generation g. VLAN_ADD commits g + 1. Restart `[COMMIT → CC_DONE]` | The new run writes no BEGIN until the frame ends. Then TBL_GEN = g + 2. The frame uses the bank of g to its end | BEGIN forced while g is held (L2): refused, ERR_STICKY bit 1, bank unchanged |
| W-SET-18 | C | 2 | TBL-04 | Largest edit: W-CTL-05 with nu 16 and nm 32 | BEGIN and COMMIT in the same pass, within 256 accesses | ERR command: no BEGIN |
| W-SET-19 | E | 2 | RXC-01 | CTRL_VLAN negotiated, filter empty, RSS off. Broadcast frames of 14 and 17 bytes with type `0x8100` | Delivered to pair 0: too short for a tag | 18 bytes with identifier 7: VLAN |
| W-SET-20 | C | 3 | CCX-06, CTL-15 | One OK case of each of the 10 commands, also VLAN_ADD of a present identifier, each with a frame of g held | TBL_GEN +1 for each. CC_DONE only after the frame has ended | ERR case: TBL_GEN +0, no wait |
| W-SET-21 | C | 2 | RXC-02, CTL-02, CTL-03, CCX-06, LOP-05 | RSS on with the table above. RSS_CONFIG with all entries 0 commits g + 1. F3 starts 0.1 before COMMIT, and its classification takes 200. Second case: 20 ms, and the TABLE events of COMMIT and of the end are both lost. Third case: the first one with both events lost, so no sweep comes between them | F3 goes to virtqueue 6. TBL_OLDEST = g and no CC_DONE until it ends, then one CC_DONE with OK. Second case: a sweep in between sets nothing, and the one after the end does. Second and third case: CC_DONE within 15 ms of the end | F3 starts 0.1 after COMMIT: virtqueue 0, and CC_DONE in the pass of the COMMIT |
| W-SET-22 | C | 2 | TBL-03, CCX-01, CCX-02 | An old generation is held when VLAN_ADD 5 arrives. LINK change 500 later, release after 1,000 | No write to TBL_CTL while it is held. The LINK event is served. Then BEGIN, COMMIT and one CC_DONE. ERR_STICKY stays 0, and no window word is read twice | Nothing held: BEGIN in the first CTRL pass |
| W-SET-23 | E | 2 | CTL-02, CCX-06, TBL-01 | TBL_GEN preset to `0xFFFFFFFF`. A frame is held over the COMMIT of VLAN_ADD 5 | TBL_GEN 0, TBL_OLDEST `0xFFFFFFFF`, no CC_DONE until the frame ends | Preset 6: 7 and 6 |
| W-SET-24 | E | 2 | CCX-01, CCX-02, SYS-02 | A command waits, once in step 4 and once in step 5. CTRL is raised, then TABLE, while the old generation is still held | Both events are served. No word of the command is read again, no second COMMIT and no CC_DONE before the end | Nothing raised |
| W-SET-25 | E | 2 | CCX-06, CTL-01 | An old generation is held. VLAN_ADD 4,096 | CC_DONE with ERR in the first CTRL pass, and no write to TBL_CTL | VLAN_ADD 5: waits in step 4 |
| W-SET-26 | E | 2 | RXC-02, HIF-02 | The classification of a broadcast frame with tag 7 takes 200. During it the link goes down, or DRIVER_OK rises with CTRL_VLAN and an empty filter | The state at its start decides: pair 0 both times | Change 0.1 before the start: LINK, and VLAN |
| W-SET-27 | E | 2 | RXC-01, BEH-03 | Frames of 0, 13, 14, 1,518 and 1,519 bytes to D. Then two false conditions at a time: 13 bytes and link down, link down and wrong address, wrong address and unknown VLAN | LENGTH, LENGTH, pair 0, pair 0, LENGTH. Then LENGTH, LINK, MODE | One false condition: LENGTH, LINK, MODE, VLAN |
| W-SET-28 | E | 2 | TBL-01, TBL-03, DEV-04 | DEFAULTS in a transaction over a bank without a reset value. BEGIN while an old generation is held. CC_DONE for an empty slot and with a wrong number. A second bit of ERR_STICKY while the first is set, then clearing one of them (L2) | Reset values, address unchanged. ERR_STICKY bit 1, then bit 3 twice, bank and slot unchanged. FATAL is set at each change | DEFAULTS and COMMIT in a legal order: ERR_STICKY 0 |
| W-SET-10 | E | 3 | RXC-01, BEH-03 | Frame of 64 bytes to D, one condition false at a time, then pairs of conditions: 13 bytes and link down, link down and wrong MAC, wrong MAC and unknown VLAN, unknown VLAN and queue HALTED, RESET_REQ and an empty ring | LENGTH, LINK, MODE, VLAN, QUEUE for the pairs. received +1 and one drop counter +1 for each | All conditions true: delivered +1 |
| W-SET-11 | E | 2 | RXC-01 | Tag VLAN 7, filter empty. Destinations: broadcast, D, promiscuous on with any address | VLAN, VLAN, delivered | Untagged: delivered three times |
| W-SET-12 | E | 2 | RXC-01 | Filter {7, 4,095}. Tag control 7 with each of the four upper bits, and `0xFFFF` | Delivered: only the low 12 bits count | An identifier that differs in one bit, also with upper bits set: VLAN |
| W-SET-13 | E | 2 | RXC-01 | Multicast `01:00:5e:00:00:01`: not listed, all-multicast, multicast overflow, unicast overflow only | MODE, delivered, delivered, MODE | Broadcast is delivered in all four |
| W-SET-14 | E | 2 | RXC-01, HIF-02 | CTRL_VLAN not negotiated, tag 7 | Delivered | Negotiated, empty filter: VLAN |
| W-SET-15 | E | 3 | BEH-03 | RX lengths 13, 14, 1,518, 1,519 to D | LENGTH +2, delivered +2, received +4 | Link down: LENGTH +2, LINK +2 |
| W-SET-16 | E | 3 | BEH-01, BEH-03, RNG-11 | Next RX chain has head 256. Two frames select the queue, (a) one after the other, (b) at the same timestamp while the CPU waits | First frame: RING_ERROR +1, queue in ERROR with cause 2. Second: QUEUE +1. received +2. (b) The first access of the pass comes between the two frames | Head 255: delivered. (b) No pass between them |

## Queue lifecycle

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-QUE-01 | E | 3 | QRC-04, QRC-01, QUE-03 | Virtqueue 1 DISABLED, `avail_idx` already 3, no doorbell. Old Q_BURST 1,250,000. Host enables it | Q_RATE = 9,765 (S: 976) and Q_BURST = 3,036, then START. All 3 chains are fetched | `avail_idx` = 0: START, no fetch |
| W-QUE-02 | C | 3 | QRC-01, QRC-03, SYS-05 | STOP with one chain in flight, of which only the write of the used index is not over. t0 = first read of STOPPING. Released at 19,899. Unit test of the comparison with elapsed 19,999, 20,000 and 20,001 (L1) | HALTED at 19,899. Used index +1. No ABORT. Unit: no, ABORT, ABORT | Released at 20,000: HALTED with or without ABORT. The chain is returned or counted as discarded, never both |
| W-QUE-03 | E | 3 | QRC-01, SYS-06 | Same operation, released at 20,101 | ABORT between 19,900 and 20,100. Used index unchanged, one discard counted | W-QUE-02 |
| W-QUE-04 | E | 3 | QRC-01, QUE-04 | Same operation. ABORTING first read at t1. Released at t1 + 19,899 | HALTED without FORCE | Released at t1 + 20,101: FORCE. The late completion changes no byte and no counter |
| W-QUE-05 | C | 3 | QRC-03, QRC-01 | Stuck chain, host disables the queue at t0 | STOP, ABORT not before 20 ms, FORCE not before 40 ms, HALTED before 60 ms | DMA latency 200: HALTED without ABORT |
| W-QUE-06 | C | 3 | QRC-01, QUE-03 | Host enables again during STOPPING, adds chain k + 1 and rings | No command until HALTED, then RESUME. Chain k + 1 is served | No re-enable: stays HALTED |
| W-QUE-07 | C | 3 | QRC-01, QRC-03 | Same with a stuck chain | ABORT after 20 ms although RUN is wanted, FORCE, RESUME | W-QUE-06 |
| W-QUE-08 | C | 4 | QRC-02, HLT-03, EVT-01 | Bad head in virtqueue 0. Then 5 sweeps | One QUEUE_ERROR event with cause 2, no command, BOOT_COUNT unchanged | CPU restart: reported once more. Host disables: STOP, HALTED, the next index is that of the bad chain |
| W-QUE-09 | C | 3 | QUE-02, QUE-01 | All 36 pairs of state and command (L2) | 9 legal pairs change the state and set the pending bit. 27 change nothing and set ERR_STICKY bit 0 | START and RESUME with host-enable 0 or DRIVER_OK 0 are illegal too |
| W-QUE-10 | E | 4 | HLT-01, QRC-05, QRC-03 | RX chain fetched at t0 and stuck. Sweeps read it at 5, 15 and 25 ms | One DMA_STUCK event at 25 ms, STOP, ABORT from 45 ms, FORCE from 65 ms, RESUME, recovery flag 0 | Released at 24 ms: no event |
| W-QUE-11 | E | 4 | HLT-01, LOP-05 | Q_AGE_US reads 20,000 in one sweep | No report in this sweep | 20,001: report |
| W-QUE-12 | C | 3 | CCX-05, QUE-08, QRC-05, HLT-01 | rx0 sticks at 0, VLAN_ADD arrives at 1 ms, rx1 sticks at 50 ms | One execution, TBL_GEN +1. CC_DONE with OK after the FORCE of rx0 and before 121 ms. The control queue reads Q_AGE_US 0 and is never recovered | Not stuck: within 10 ms |
| W-QUE-17 | C | 4 | QRC-05, QRC-02, CCX-05 | An RX DMA sticks, the next chain of the queue is malformed (ERROR), then VLAN_ADD | DMA_STUCK within 35 ms, STOP, ABORT, FORCE, RESUME. The command completes within 120 ms. The queue meets the bad chain again and is reported again | ERROR without a stuck DMA: no recovery |
| W-QUE-18 | E | 6 | QRC-04 | Policy x = 1,000 for queue 0, accepted at LINK_RATE 1,000,000. Rate rises to 10,000,000, queue 0 starts | Q_RATE = 1,000 before START, never 9,765 | x = none: 9,765 |
| W-QUE-19 | E | 4 | QRC-05 | A new DMA sticks 1 ms after each RESUME, three times | Three recoveries, three events, no restart. Other queues keep running | One stuck DMA: one |
| W-QUE-20 | E | 3 | CCX-05, QUE-07, QRC-05 | rx0 sticks at 0, VLAN_ADD arrives at 1 ms. The write of its status byte also sticks once | Control queue recovered, chain fetched again, one used element. Status visible before 216 ms | Status write not stuck: before 121 ms |
| W-QUE-13 | C | 3 | QUE-07, CTL-04 | Control queue is aborted while a command waits, then resumed | Slot emptied. The same chain is fetched again, runs, completes once. One used element | RX chain aborted: the next frame fetches it again, and it is returned once |
| W-QUE-14 | E | 3 | SYS-06, QRC-01 | Q_RATE 0, TX chain waiting. STOP | Q_INFLIGHT 0, Q_AGE_US 0, Q_THROTTLED reads 1 after a clear. HALTED at once. Next index still names this chain | Rate 9,765: the 1,518-byte frame leaves |
| W-QUE-15 | E | 4 | HIF-03, HLT-03 | Three runs, each without one of VERSION_1, CTRL_VQ and MQ. DRIVER_OK raised by the in-process host | No START. One FEATURES event with the low feature word. No restart | All features: 9 START commands |
| W-QUE-16 | E | 3 | QUE-01, DEV-04 | Host-enable 1 → 0 → 1 `[clear of the pending bit → read]` | Pending bit set again. No command | One change only: STOP |
| W-QUE-21 | C | 3 | QRC-06, QRC-05 | rx0 sticks. The host wants RUN | The pass with FORCE reads Q_STATE again and writes RESUME | Host-enable 0: FORCE is the only command of the pass |
| W-QUE-22 | E | 3 | QRC-05, CCX-05 | A sweep reads Q_AGE_US 20,001 of virtqueue 1 | STOP in the pass of this sweep | 20,000: no command |

## Races

Every row runs with the exact interleaving, then with the host event moved one
access earlier and one access later.

| ID | Set | Stage | Rules | Interleaving | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-RAC-01 | C | 3 | RST-01, SYS-05, HRS-01 | R1. 2 RX, 2 TX and 1 control chain in flight, latency 200. RESET_REQ at t0 | ABORT on every queue in RUN. Buffers may still be written. No used element, no notification. A frame that arrives after t0 counts as QUEUE. RELEASE on all 9, then RESET_DONE | No chain in flight: same commands |
| W-RAC-02 | C | 3 | RST-05, QRC-01, QUE-04 | R2. One stuck TX chain, RESET_REQ at t0 | ABORT, FORCE not before 20 ms, RELEASE in the pass of FORCE, RESET_DONE before 40 ms | Released 19.8 ms after ABORTING is seen: no FORCE |
| W-RAC-03 | C | 3 | QUE-03, QRC-01 | R3. `[STOP → HALTED]` host adds 2 chains and rings twice | Doorbells read no memory. After enable and RESUME both chains are served without a new doorbell | Chains added after RESUME |
| W-RAC-04 | C | 3 | QUE-04, SYS-05, RST-01 | R4. Stuck TX and RX chains, reset, FORCE, RELEASE, RESET_DONE, START with the same buffers holding a new pattern. Old DMA completes 5 after START | New pattern, used index, Q_INFLIGHT and counters are unaffected | Old DMA completes 5 before FORCE: discarded, FORCE not issued |
| W-RAC-05 | C | 3 | COA-05, COA-02 | R5. Setting (4, 100). Chain 1 used at t0, chain 2 in flight until 150. STOP at 90. Timer due at 100 in STOPPING | Nothing at 100. One notification at 150, with HALTED, that covers both chains | RESET_REQ at 95: ABORT, no notification |
| W-RAC-06 | C | 3 | RST-04, CCX-03, QUE-07 | R6. Command waits for generation g. RESET_REQ, control queue ABORT, then the frame of g ends | Slot empty. No status byte and no CC_DONE write. ERR_STICKY stays 0 | Reset after CC_DONE: status visible |
| W-RAC-07 | C | 4 | SYS-02, CCX-03 | R7. Restart `[last window read → BEGIN]` | Slot still FULL, same CC_SEQ. The command runs. One completion | Restart after CC_DONE: nothing runs |
| W-RAC-08 | C | 4 | DEV-03, CTL-03 | R8. Restart after BEGIN and 10 of 32 table writes | Active bank unchanged, transaction closed. The rerun commits once | Restart before BEGIN |
| W-RAC-09 | C | 4 | SYS-02, CTL-04 | R9. Restart `[COMMIT → CC_DONE]`, VLAN_ADD 5 | TBL_GEN +2 in total, bank equal to one execution, one status OK | No restart: +1 |
| W-RAC-10 | C | 3 | QRC-01, HRS-02 | R10. RESET_REQ with virtqueue 0 STOPPING, 1 HALTED, 2 ABORTING, 3 ERROR, 4 DISABLED, 5 RUN | ABORT, RELEASE, none, ABORT, none, ABORT. ABORTING keeps its first deadline | Same states without reset: the RUN column applies |
| W-RAC-11 | C | 3 | DEV-02, QUE-02, SYS-08 | R11. RESET_REQ `[read of HOST_STATE → START]` | START refused, ERR_STICKY bit 0 set and cleared, trace record, sweep, no MISUSE event, no restart. The model marks it as explained by R11. The reset completes | RESET_REQ after START: ABORT follows |
| W-RAC-12 | C | 1 | DEV-05, DEV-04 | R12. Level changes `[clear → read]`, for events 1, 3, 4, 6 and 7 | The first read sees the new level. The bit is set again. The extra pass has no further effect: it writes only the clear, its trace record, the watchdog and HOST_STATUS with the present value. From stage 2 on the first pass that reads FULL also answers the command, with exactly one CC_DONE: number 1, ERR. The extra pass finds the empty slot | Change before the clear: one pass |
| W-RAC-13 | C | 3 | QUE-02, SYS-08, QRC-01 | R13. Between read and command: (a) STOPPING becomes HALTED before ABORT at 20 ms, (b) ABORTING becomes HALTED before FORCE, (c) host disables before START, (d) before RESUME | Refused, marked as explained by R13, no MISUSE event. The next pass acts on the new state | DMA ends after the ABORT access: discarded chain, no illegal command |
| W-RAC-14 | C | 3 | HRS-01, RST-03, RST-04 | Command FULL and not started. RESET_REQ. The scheduler lets the CTRL event run in each pass until the control queue is aborted | DEFAULTS commits only after all queues are DISABLED. At RESET_DONE the bank equals the reset values | Command completed before RESET_REQ |
| W-RAC-15 | C | 5 | VHU-04, QUE-02, SYS-05 | GET_VRING_BASE `[read of Q_HOST → START]` | Reply with the configured base. START refused. No memory access | GET_VRING_BASE after START: reply after HALTED |
| W-RAC-16 | C | 3 | COA-05, SYS-06 | TX (8, 1,000,000). 3 chains used and unreported, the fourth sticks. Recovery: STOP, ABORT, FORCE | One notification at HALTED for the 3 chains, then RESUME | The same with RESET_REQ: none |
| W-RAC-17 | C | 4 | CCX-03, RST-03, TBL-03 | A frame holds g. VLAN_ADD 5 commits g + 1. CPU restart. The new run waits in step 4. RESET_REQ, ABORT, DEFAULTS, RESET_DONE, then one more TABLE event | No BEGIN for the command. TBL_GEN = g + 2, from DEFAULTS. VLAN filter empty, ERR_STICKY 0. The same after DRIVER_OK with another command in the slot | No reset: the command commits g + 2 and VLAN 5 is set |
| W-RAC-18 | C | 3 | QRC-01 | R14. Virtqueue 0 is STOPPING with a chain that ends at 5,000. The host enables it again 1 before the end, then 1 after it | RESUME once in both orders, no ABORT | No enable: HALTED |
| W-RAC-19 | C | 3 | BEH-03, QUE-06, DEV-07 | R15, DMA latency 200. The classification ends 0.1 before and 0.1 after the access of STOP. The same with ABORT and with RESET_REQ | Before: a chain is fetched, and the frame counts as delivered, as DISCARD, and as DISCARD again, because ABORT follows. After: QUEUE, and no chain is fetched | The queue stays in RUN: delivered twice |
| W-RAC-20 | C | 3 | QUE-03 | R16. Doorbell 0.1 before and 0.1 after the access of START, the same with RESUME | The chain is fetched exactly once | No doorbell at all: fetched once |
| W-RAC-21 | E | 3 | QUE-07, QUE-09, RST-04 | R6. ABORT of the control queue while the write of the status byte is in flight, in a reset and in a recovery | The byte becomes visible, the used index does not move. Recovery: the same chain is fetched again and completes once. Reset: never | ABORT after the used index: the chain is returned |

## Coalescing

The setting is (packets, µs). t0 is the time at which the first used chain is
visible.

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-COA-01 | E | 3 | COA-02 | (4, 100). Chains at 0, 10, 20 | One notification at 100 | Fourth chain at 30: one at 30, none at 100. A fifth at 40: timer at 140 |
| W-COA-02 | C | 3 | COA-02, BEH-01 | (4, 100). Chains at 0, 10, 20, 100 | One notification at 100 that covers 4 chains | Fourth at 101: one at 100 for 3 chains, next due at 201 |
| W-COA-03 | C | 3 | COA-01 | (0, 100) and (4, 0). Chains at 0, 10, 20 | Three notifications each | (1, 100): three as well |
| W-COA-04 | C | 3 | COA-03, TBL-02 | (4, 1,000), chains at 0, 10, 20. COMMIT of (3, 1,000) at 50 | One notification at 50 | COMMIT of (4, 51) at 50: one at 51 |
| W-COA-05 | E | 3 | COA-03 | Same, COMMIT of (4, 50) at 50, then (0, 0) in another run | One notification at 50 in both | COMMIT of (5, 1,000): one at 1,000 |
| W-COA-06 | E | 3 | COA-02 | TIME_US = 1,000 at t0. (2, `0xFFFFFFFF`). A 32-bit deadline would be 999 | No notification within 10 s | Second chain at 10 s: one notification then |
| W-COA-07 | E | 3 | COA-04 | TX (4, 100), RX (0, 0) | RX notifies per chain on all pairs, TX does not | Exchanged directions |
| W-COA-08 | E | 3 | COA-05 | (4, 1,000). One chain used at 0, STOP at 10, nothing in flight | One notification, then HALTED | Same with ABORT after a stuck chain: one notification. With RESET_REQ: none |
| W-COA-09 | E | 3 | COA-01 | Largest values for both directions, then a control command | The control queue notifies at its used index | RX chain at the same time stays silent |
| W-COA-10 | C | 3 | RNG-03, COA-02 | (2, 100). Chains at 0 and 10 with `avail.flags` = 1, flag cleared at 20 | No notification at 10 and none at 100: both chains count as reported. Chains at 200 and 210: one at 210 | Flag 0: one at 10 |
| W-COA-11 | C | 3 | COA-02, COA-05 | (2, 1,000). Four chains in flight, STOP at 0, chains used at 10, 20, 30, 40 | Nothing at 20. One notification at 40, with HALTED | Same chains in RUN, and in ERROR after a bad fifth chain: one at 20 and one at 40 |

## Reset

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-RST-01 | C | 3 | RST-03, HRS-01, TBL-01 | Set every field of the bank to a non-reset value, change the link, count 10 frames. Reset (S, R) | At RESET_DONE each window word equals the reset table. MAC, link and counters as before | A second reset changes nothing |
| W-RST-02 | C | 3 | HRS-01, QUE-05 | One frame has started classification and has no queue yet when the last queue becomes DISABLED. If the classifier is instantaneous, TBL_OLDEST is scripted in a unit test | BEGIN only after TBL_OLDEST = TBL_GEN, RESET_DONE after it is equal again | No frame: no wait |
| W-RST-03 | E | 3 | QUE-05 | RESET_DONE with one queue HALTED. Then without RESET_REQ (L2) | Refused, ERR_STICKY bit 2, RESET_REQ kept | All DISABLED: accepted |
| W-RST-04 | C | 3 | RST-02, QUE-06 | Host rings all queues after RESET_DONE and before DRIVER_OK, with chains waiting. A used chain was waiting for a notification | No ring read, no notification | After DRIVER_OK: chains served |
| W-RST-05 | C | 4 | HRS-02, SYS-02 | Restart after each access of W-RAC-02 and W-RST-01 | Same final state. One accepted RESET_DONE. DEFAULTS once per request and CPU start | No restart: DEFAULTS once |
| W-RST-06 | C | 3 | RST-05 | All 9 queues have a stuck chain | FORCE on 9 queues, each with its RELEASE in the same pass. RESET_DONE before 40 ms | One stuck: same bound |
| W-RST-07 | E | 3 | HIF-04, RST-02, LNK-01 | Link goes down between RESET_DONE and DRIVER_OK | `status` = 0. No notification before DRIVER_OK, and exactly one when it rises | Link unchanged: none. Link down in normal operation: status first, then one notification |
| W-RST-08 | E | 3 | RST-03, CTL-14 | MAC_ADDR_SET A, driver reload. The new driver reads `mac` before the reset and sends no MAC_ADDR_SET | Reads A. After RESET_DONE frames to A are delivered to pair 0 | After power loss: `02 4e 49 43 00 01` |
| W-RST-09 | E | 3 | RST-04, CTL-04 | RESET_REQ `[COMMIT → CC_DONE]` in the same handler, before the control queue is aborted | CC_DONE is accepted and the status is written. After RESET_DONE no status byte is written until DRIVER_OK. Settings are the reset values. With MAC_ADDR_SET the address is the new one | ABORT before COMMIT: discarded, no status, old address |
| W-RST-10 | E | 6 | RST-03 | Policy X, then a host reset | QOS_GET returns policy X. The next allocation uses it | Reset with the default policy |
| W-RST-11 | C | 3 | RST-05, HRS-01 | All 9 queues have a stuck chain. Every event is raised again after each clear. A frame starts its classification of 200 just before the COMMIT of the defaults | RESET_DONE after the frame has ended, and before 40 ms | W-RST-06 |

## Vhost adapter

Run by an in-process front end that sends the messages of QEMU 10.2, and in L8.

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-VHU-01 | C | 5 | VHU-01, HIF-01 | GET_PROTOCOL_FEATURES, GET_FEATURES | Protocol bits 0, 3, 5, 9 = `0x229`. Device features `0x10200001_00CF0020` plus the vhost protocol bit 30 | The guest negotiates all ten |
| W-VHU-02 | C | 5 | VHU-02, STA-02 | GET_FEATURES and GET_CONFIG while FW_STATE is 0 at power-on | Answers only after FW_STATE 1, before 10 ms | First start ends in FW_STATE 2: answered too. FW_STATE 0 after a later CPU restart: answered at once |
| W-VHU-03 | C | 5 | VHU-03 | Order kick then enable, and enable then kick | Host-enabled at the second message in both | Kick with the "no descriptor" bit: not enabled |
| W-VHU-04 | E | 5 | VHU-04, SYS-05, QRC-03 | GET_VRING_BASE with 3 chains in flight, next_fetch 42 | Reply 42 after HALTED. No later write for this queue. Other queues go on | Stuck chain: reply before 60 ms |
| W-VHU-05 | C | 5 | VHU-04 | Reload: old control index 57. SET_VRING_BASE 0, RESET_REQ. GET_VRING_BASE before the control queue is released from HALTED | Reply 0. The next start therefore requests a reset | Pause without a new SET_VRING_BASE: reply 57 |
| W-VHU-06 | C | 5 | VHU-05 | Data queues with base 0 and control queue base 39. Then control base 0 | First: no reset, settings unchanged, RESUME. Second: RESET_REQ before any host-enable is shown | Control base 65,535: resume |
| W-VHU-07 | E | 5 | VHU-05 | Exactly 65,536 control commands, pause, resume | Reported as a reset. This is the documented limit | 65,537 commands: base 1, resume |
| W-VHU-08 | E | 5 | VHU-06, DEV-02 | Enable 8 of 9 queues, then the ninth | DRIVER_OK only after the ninth and with RESET_REQ clear | RESET_REQ still set: raised after RESET_DONE |
| W-VHU-09 | C | 5 | HIF-04, LNK-01 | Link down, up, up again at the same state | `status` 0, 1 and two notifications. The third event changes nothing | Rate change only: no notification |
| W-VHU-10 | E | 5 | HIF-01, CTL-14 | Read all 24 configuration bytes after MAC_ADDR_SET A, link up, primary | `02 11 22 33 44 55 01 00 04 00 00 00 ff ff ff ff ff 28 80 00 3f 00 00 00` | S: byte 8 is `02` |
| W-VHU-11 | E | 5 | QUE-07, VHU-04 | Pause while a command waits for a stuck RX DMA, control queue next_fetch 58 | ABORT after 20 ms, reply 57, the index of the aborted chain. After resume the command is fetched again and completes | Command completes in STOPPING: reply 58 |
| W-VHU-12 | C | 5 | VHU-06, HIF-03 | Driver without MQ: only virtqueues 0, 1 and 2 get a kick descriptor | DRIVER_OK never rises. No START, no event | All 9 configured: DRIVER_OK |
| W-VHU-13 | E | 5 | VHU-06, VHU-03 | Pause and resume. After the pause only virtqueue 1 is enabled | DRIVER_OK stays set. Virtqueue 1 gets RESUME at once, the others stay HALTED | After a reload: nothing starts before all 9 are enabled |
| W-VHU-14 | C | 3 | VHU-07 | One RX and one TX chain with `avail.flags` 0. The observer records each call of the three order functions together with the ring accesses | Acquire read of the available index before the first ring entry. Element, release write of the used index, full barrier, read of `avail.flags`, in this order. No other function accesses an index or a flag | `avail.flags` = 1: same order, no notification |
| W-VHU-15 | C | 3 | BEH-05 | Guest clock with a scripted monotonic clock, all queues in RUN. The clock jumps by 1 s between two polls | TIME_US rises by 100 ms in steps of at most 1 ms. Sweeps run, no CPU restart. 900 ms are recorded as cut | Jump of 50 ms: rises by 50 ms, nothing cut |
| W-VHU-16 | C | 5 | VHU-08, RST-05, SYS-05 | The connection closes with 2 RX and 2 TX chains in flight, one of them stuck, and a control command in the slot. A new front end connects at once | RESET_REQ, then RESET_DONE before 40 ms. Guest memory is unmapped only after it. The new connection is served afterwards and finds the reset values and the old MAC address. BOOT_COUNT unchanged | Close before any queue was enabled: no reset, next connection served at once |
| W-VHU-17 | C | 3 | VHU-09 | A queue that is host-enabled gets a new call descriptor. The test is the front-end at the socket of `nic_device` | The new descriptor is signalled once, the old one is not | Queue not host-enabled: no signal |
| W-VHU-18 | C | 3 | VHU-10 | A chain is in flight. `set_memory` maps the same guest addresses to other bytes. Then a second chain (L2) | The first chain changes the old bytes only, the second the new ones only | No chain in flight |
| W-VHU-19 | C | 5 | VHU-11, HIF-04 | Every queue is stopped by a pause. The link goes down, then the pause ends | No message during the pause. One notification after the first enable | Link down while one queue is enabled: at once |

## Linux guest (L8)

The commands run in the guest. The observation is made at the device. The guest
has 2 CPUs, so Linux starts with 2 queue pairs, and `ethtool` sends nothing when
the pair count does not change.

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-GST-01 | C | 5 | HIF-01, CTL-10, CTL-14, CTL-15, CTL-16, COA-04 | `ip link set eth0 address 02:11:22:33:44:55`. `ip link set eth0 promisc on`. `ip link add link eth0 name eth0.7 type vlan id 7`. `ethtool -L eth0 combined 4`, then `combined 2`. `ethtool -C eth0 rx-usecs 50 rx-frames 8` | The commands at the device contain, in this order: 1/1, 0/0 with 1, 2/0 with `07 00`, 4/0 with `04 00`, 4/0 with `02 00`, 6/1 with `08 00 00 00 32 00 00 00`. Others may lie between them: Linux 6.8 also sends 0/1 and 1/0 after a mode change, and 6/0 before 6/1. Status OK and the bank holds each value | The opposite command restores the old bank value |
| W-GST-02 | C | 5 | CTL-20, CTL-22 | Guest with 2 CPUs. `ethtool -L eth0 combined 4`, `ethtool -X eth0 equal 4` | RSS_CONFIG with entries 0 to 3 returns OK, whatever `max_tx_vq` holds. The value is recorded. Four flows reach the virtqueues of their hash | `equal 2`: entries 0 and 1 |
| W-GST-03 | C | 5 | VHU-04, VHU-05, VHU-06 | Traffic in both directions. QEMU pause for 1 s, then resume | No RESET_REQ. Settings unchanged. Traffic continues without a driver message | Pause without traffic |
| W-GST-04 | C | 5 | VHU-05, RST-03, HIF-01 | Driver [reload](../plan.md#stage-0-riskiest-assumption-first) after W-GST-01 | One reset. Bank equals the reset table, address A kept. Traffic works | Reload with factory settings |
| W-GST-05 | C | 5 | SYS-03, SYS-04, SYS-02 | 100 CPU restarts under ping of 1,400 bytes and during `ethtool -L` | No carrier change, no driver reset, no lost ping, every command returns | Same traffic without restarts |
| W-GST-06 | C | 5 | LNK-01, HIF-04 | Link down for 1 s, then up | `ip link` shows NO-CARRIER, then LOWER_UP. Two configuration notifications | Rate change only: no change in the guest |
| W-GST-07 | C | 3 | HIF-01, CTL-10, SYS-06 | Smoke test on the real firmware and device model: boot, then 100 pings of 1,400 bytes. No pause, reload or restart | The guest negotiates all ten features. Every control command returns OK. 100 replies. Each fetched chain is returned once | Same traffic on the fixed-answer device of stage 0 |

## CPU restart

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-CPU-01 | C | 4 | SYS-01, SYS-02, HRS-02 | The [sweep](plan.md#restart-sweep) over the start sequence, control commands, host reset and queue operations (S, R) | Equal results, one acknowledgement each | Uninterrupted run |
| W-CPU-02 | C | 6 | SYS-02, MBX-01, MBX-04 | QOS_SET, `seq` 1. Restart after each of the 98 record writes | Writes 1 to 97: old policy is loaded, the request runs. Write 98: new policy is loaded, stored reply. Always one published reply with status 0 | Restart after MB_DONE: slot empty |
| W-CPU-03 | C | 4 | SYS-03, STA-01, DEV-03, DEV-06 | Restart while idle, all queues in RUN, link up | No write to Q_CMD, Q_RATE, TBL_CTL, HOST_STATUS with a new value, or RESET_DONE in the first 2 ms. No notification. Pending bits: all except TIMER, and all 9 queues | A host disable at the same time: one STOP |
| W-CPU-04 | E | 6 | SYS-04, SYS-03 | 4 TX queues saturated at their rates, restart by cause 1 after a 100 ms hang | Each limiter keeps its rate. The first period only samples. Q_RATE is first written in the second | No hang: rates follow each period |
| W-CPU-05 | C | 6 | QOS-04, SYS-04 | Q_BYTES is 3,000,000,000 at restart | First period: reads the counters, clears Q_THROTTLED, writes no rate. Second period: `sent` from the difference only | Q_BYTES 0 |
| W-CPU-06 | E | 4 | QRC-01, QRC-03 | STOPPING since 15 ms with a stuck chain. Restart | ABORT 20 ms after the first read of the new start, not at 20 ms | No restart: ABORT at 20 ms |
| W-CPU-07 | E | 4 | SYS-02, DEV-03 | Two restarts: one inside the settings transaction, one after COMMIT of the rerun | TBL_GEN +2, one completion | One restart: +1 |
| W-CPU-08 | E | 1 | FWK-01, SYS-02 | Fill the state structure with `0x00`, `0xA5`, `0xFF` at restart | Equal register traces | Cold start |
| W-CPU-09 | E | 4 | STA-02, RET-01 | Start with both records valid, both invalid, one invalid, and after a watchdog restart | FW_STATE 1 within 10 ms in all four. After the watchdog restart the record is committed before FW_STATE | Cause 2: no commit in the start sequence |
| W-CPU-10 | E | 4 | STA-03, SYS-03, HLT-01 | Corrupt both `valid` words, restart. Bank has PROMISC on and 3 VLANs | Default policy. Bank unchanged. CONFIG_LOST once, last `seq` 0 | One slot valid: no event |
| W-CPU-11 | E | 4 | HRS-02, RST-05 | Restart 10 ms into a reset with a stuck chain | RESET_DONE before 40 ms after the first pass of the new start | No restart: before 40 ms after the request |
| W-CPU-12 | E | 3 | SYS-08, HLT-03, SYS-07 | 20,000 requests with 30% illegal content and all ring errors, no injected fault | BOOT_COUNT unchanged | Injected loop: one restart |
| W-CPU-13 | C | 7 | BEH-02, BEH-01, FWK-02 | W-RAC-02, W-CTL-14 and one seed of 20,000 steps in both builds, and twice in one build (R) | Equal traces of time, address, value | A changed schedule decision changes the trace |
| W-CPU-14 | E | 6 | SYS-02, MBX-01 | QUEUE_GET, STATS_GET and QOS_GET with a restart before the commit | Same status. Counter and state values are those of the second run | Restart after the commit: stored payload, new `boot_id` |
| W-CPU-15 | C | 6 | SYS-01, SYS-02, MBX-04, MBX-05 | The sweep over QOS_SET accepted and rejected, one query and RESTART (S, R) | Equal results, one published reply each | Uninterrupted run |
| W-CPU-16 | E | 6 | SYS-02, QOS-14 | The sweep over a rate raise, a rate drop and a link rate drop | After every prefix of the writes the sum stays ≤ `C` if it was before. The rates two periods later equal the uninterrupted run | Uninterrupted run |
| W-CPU-17 | C | 1 | STA-01, STA-02, DEV-06 | Power-on, then a start with cause 2 | FEAT_OFFER `0x00CF0020`, `0x10200001`. FW_STATE 1 within 10 ms. No queue command, rate or setting written before it. Second start: all event bits except TIMER are pending | HW_ID `0x4E494332`: FW_STATE 2, then only WDOG_FEED writes |
| W-CPU-18 | C | 7 | RET-02, SYS-02, FWK-01 | RV32: restart after every instruction of VLAN_ADD and of one record commit (R) | Previous or new record loadable. Command completes once with equal settings. State structure equal to a cold start before the first pass | Native restart after the same device access |
| W-CPU-19 | C | 1 | DEV-03, DEV-06 | CPU restart 100 ns before the sweep timer is due, and one with TIMER pending | TIMER_ON is 0 and TIMER not pending after the restart. The first sweep comes 10 ms after the new start time | Restart 5 ms before the timer is due |
| W-CPU-20 | E | 2 | STA-01 | HW_CAPS with `P` 0, `P` 5, 17 unicast entries and 33 multicast entries, one at a time. The same with 128 added to one size | FW_STATE 2, then only WDOG_FEED writes | `P` 4 with 16 and 32 entries, and with 15 and 31: FW_STATE 1 |
| W-CPU-21 | C | 3 | LNK-01, SYS-02, DEV-06 | The link goes down between the CPU restart and the first LINK pass, once with its own LINK event lost | HOST_STATUS 0 after the first LINK pass | Link unchanged: HOST_STATUS stays 1 |

## Retained record

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-RET-01 | C | 4 | RET-02, RET-03, MBX-05 | Commit generation 2 over an invalid slot B. Stop after write k = 0 to 98 (S, R) | Order: `valid` = 0, 95 words without `crc`, `crc`, `valid`. k ≤ 97 loads generation 1, k = 98 loads 2 | Slot A is never written |
| W-RET-02 | C | 4 | RET-01 | Primary, default content. A: generation `0xFFFFFFFF`, `crc` `0xAE1CD879`. B: generation 0, `crc` `0x3ADBD4F7` | B is loaded. The next commit writes generation 1 into A | A: 1 with `crc` `0x8FF084CE`. B: 2 with `crc` `0x8BFC72C4`. B is loaded |
| W-RET-03 | E | 4 | RET-03 | Slot B starts `4f 43 45 52 03 00 00 00 74 01 02 00 35 48 a8 29`: version 2 with correct `crc`. Slot A: generation 2 | A is loaded | Version 1 with `crc` of its content: B |
| W-RET-04 | E | 4 | RET-03 | Slot B starts `4f 43 45 52 03 00 00 00 70 01 01 00 d7 21 78 c4`: length 368 with correct `crc` | A is loaded | Length 372 |
| W-RET-05 | C | 4 | RET-03 | Flip each of the 3,104 bits of the newer record, one at a time (L1) | The older record is loaded each time | No flip: the newer |
| W-RET-06 | E | 4 | RET-02, RET-01 | Three commits from A = 5 valid, B invalid | Targets B, A, B with generations 6, 7, 8 | A = 5, B = 4: target B first |
| W-RET-07 | C | 4 | RET-04 | 3 faults at t0 with no request. Restart before the next sweep, and after it | Counters lose at most these 3. After the sweep none is lost | No fault: the sweep writes no record |
| W-RET-08 | E | 4 | RET-04, HLT-04 | Restart with cause 1. Then a second restart after FW_STATE is written | The abnormal count is 1 and in the record before FW_STATE is written | Cause 2: count 0 |
| W-RET-09 | C | 4 | STA-03, RET-03 | Power loss, retained RAM filled from 100 seeds | Defaults each time, trace header rebuilt | Restart: contents kept |
| W-RET-10 | E | 4 | RET-02, SYS-02 | Restart after k = 1 to 97, then at every write of the next commit | The surviving record is never the target | One restart |

## Mailbox and events

HW_CAPS is `0x20100104` in the primary and `0x02020102` in the small profile.

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-MBX-01 | E | 6 | MBX-02 | HELLO `01 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 93 20 50 bd` on a new device | Status 0, payload: last `seq` 0, `crc` 0, version, HW_CAPS | `seq` 5 with `crc` `85 fd 09 c7`: E_ARG, last `seq` still 0 |
| W-MBX-02 | C | 6 | MBX-04, MBX-05, QOS-02 | The QOS_SET bytes of the [management](../spec/management.md#commands) specification, BOOT_COUNT 1 | Reply `01 10 01 00 01 00 00 00 00 00 00 00 01 00 00 00 2f bc 60 f4`, after the `valid` write | Any payload bit changed: E_CRC, retry flag set, `seq` free |
| W-MBX-03 | E | 6 | MBX-01 | Same request again after one restart | Reply `01 10 01 00 01 00 00 00 00 00 00 00 02 00 00 00 cc bb ef 7a`. No record write | `seq` 2: executed |
| W-MBX-04 | E | 6 | MBX-02 | `seq` 1 again with weight 3 for queue 2, `crc` `8b c6 65 bd` | E_SEQ. Policy, last `seq` and stored reply unchanged | Original bytes: stored reply |
| W-MBX-05 | E | 6 | MBX-03 | Last `seq` `0xFFFFFFFE`. STATS_GET group 0, `seq` `ff ff ff ff`, `crc` `6a 8b 1a 04`. Then HEALTH_GET `seq` 0, `crc` `87 56 d4 9b` | Both status 0 | `seq` 1 after `0xFFFFFFFF`: E_SEQ |
| W-MBX-06 | E | 6 | MBX-02 | QOS_GET with `length` 1 and 20 bytes, `crc` `67 c6 df 9b` | E_LEN: `01 11 01 00 01 00 00 00 00 00 01 00 01 00 00 00 49 57 40 cc` | `length` 0: status 0 |
| W-MBX-07 | E | 6 | MBX-02 | `02 7f`, `seq` 9, `crc` `27 d4 31 23`: version, opcode and `seq` are wrong | E_PROTO | Version 1, opcode `7f`, `seq` 1, `crc` `a2 06 8b ff`: E_OPCODE |
| W-MBX-08 | E | 6 | MBX-03, MBX-01 | STATS_GET group 2, `seq` 1, `crc` `d5 1c 5e 3b`. Repeat it. Then a new `seq` 1 | E_ARG, E_ARG from the store, E_SEQ. `seq` 2 is next | Group 1 |
| W-MBX-09 | E | 6 | MBX-03 | QUEUE_GET 9. LOG_READ offset 2, and kind 3 offset 0 (`crc` `eb 45 c9 1c` for `seq` 1). `length` 4 for QOS_GET | E_ARG each, `seq` used | QUEUE_GET 8. LOG_READ kind 0 offset 2,056: empty, status 0 |
| W-MBX-10 | C | 6 | MBX-07, SYS-02, HLT-05 | RESTART `seq` 7, `crc` `96 b4 43 da`, BOOT_COUNT 1 | Record commit, reply `01 40 01 00 07 00 00 00 00 00 00 00 01 00 00 00 e9 02 bb f9`, then START_CAUSE 2. Resend: stored reply, no second restart | HELLO: no restart |
| W-MBX-11 | C | 6 | MBX-06, LOP-02 | Request while QUEUE stays pending in every pass | Reply within 20 ms | Idle device |
| W-MBX-12 | C | 4 | EVT-01, EVT-02 | 33 events since power-on, no client | Numbers 0 to 32. Entry 0 holds number 32. EVT_HEAD 33. The firmware never waits | 32 events: entry 0 holds number 0 |
| W-MBX-13 | E | 4 | EVT-01, SYS-03 | Restart `[entry written → EVT_HEAD]` with head 31 | The next event has number 31 again. No number is skipped | Restart after EVT_HEAD: number 32 |
| W-MBX-14 | E | 6 | TRC-01 | 257 trace records, then a failed check at a known event, restart | Count ≥ 257, oldest record replaced. Panic words: `0x50414E43`, 1, program counter, TIME_US, event, count. LOG_READ kind 0 offset 0 starts with `43 41 52 54`, records start at offset 8 | Illegal instruction: cause word 2. No panic: magic is absent after power-on |
| W-MBX-15 | C | 6 | MBX-02, MBX-03 | Power loss while `seq` 6 is unanswered. BOOT_COUNT is 1 before and after | The connection closes. HELLO on the new one returns last `seq` 0. The client does not repeat 6 and continues with `seq` 1: status 0 | Lost reply without power loss: HELLO returns 6 or 5, the request is repeated unchanged |
| W-MBX-16 | E | 6 | MBX-02, SYS-07 | Messages of 19 and 257 bytes | The model closes the connection. MB_STATE stays empty, last `seq` unchanged | 20 and 256 bytes reach the firmware |
| W-MBX-17 | E | 6 | EVT-01 | LOG_READ kind 2 after 3 events | 48 valid bytes. Entry `k` starts with number `k`. A client that polls sees every number once | 40 events between two polls: the client sees the gap of 8 |
| W-MBX-18 | E | 6 | MBX-01, MBX-03 | The client closes the connection while its QOS_SET is in the slot | The request runs once, commits, MB_DONE is accepted, ERR_STICKY stays 0, the reply is dropped. HELLO on a new connection returns its `seq`, the repeated request gets the stored reply | Connection kept: reply delivered |
| W-MBX-19 | E | 6 | MBX-02 | New device, no reply stored, last `seq` 0 and `crc` 0. STATS_GET `seq` 0 with payload `3d e7 e9 22`, whose `crc` is `00 00 00 00` | E_SEQ: nothing is stored, so nothing is repeated | After `seq` `0xFFFFFFFF` the same request is new: E_ARG, because the group is unknown |
| W-MBX-20 | E | 6 | TRC-01 | HELLO, LOG_READ, QOS_SET rejected with E_ARG, and a rate that goes from 9,765 to 2,000,000 | Trace records 10 with `0x0100`, none, 10 with `0x1007`, 8 with 2,000 | Rate unchanged: no record 8 |

## Transmit bandwidth

L1 for the calculation and L3 for the register sequence. `C` = 10,000,000 and
`f` = 9,765 unless given. `none` is `0xFFFFFFFF`.

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-QOS-01 | C | 6 | QOS-10, QOS-11 | Policy X, all d = `C` | Round 1: L = 7,970,705, shares 1,594,141 · 1,594,141 · 3,188,282 · 1,594,141, queue 3 done. Round 2: L = 6,980,470. Result 3,745,118 · 1,754,882 · 3,500,000 · 1,000,000 | d of queue 0 = 0: 9,765 · 3,000,000 · 5,990,235 · 1,000,000 |
| W-QOS-02 | E | 6 | QOS-10 | `C` = 10,243, four equal queues | 2,561 · 2,561 · 2,561 · 2,560 | `C` = 10,240: 2,560 each |
| W-QOS-03 | C | 6 | QOS-10, QOS-11 | w = 1 each, d = 3,330,078 · none · none · 0. L = 9,960,940, share 3,320,313 = need of queue 0 | 3,330,078 · 3,330,079 · 3,330,078 · 9,765. Queue 0 gets no remainder unit | d of queue 0 = 3,330,079: 3,330,079 · 3,330,078 · 3,330,078 · 9,765 |
| W-QOS-04 | C | 6 | QOS-12 | x = 1,000,000 · 2,500,000 · 3,100,000 · none, all d = none | 3 rounds: 1,000,000 · 2,500,000 · 3,100,000 · 3,400,000 | One queue in RUN with x = 1,000,000: 1,000,000 |
| W-QOS-05 | E | 6 | QOS-10 | w = 255, 1, 1, 1, all d = none | 9,854,881 · 48,373 · 48,373 · 48,373 | `C` = 100,000,000 (L1 only): 98,548,784 · 483,739 · 483,739 · 483,738 |
| W-QOS-06 | E | 6 | QOS-10, QOS-11 | d = 1,000,000 · 2,000,000 · 0 · 3,000,000 | Exactly these with 9,765 for queue 2. Sum 6,009,765 = Σe | No queue in RUN: no write |
| W-QOS-07 | E | 6 | QOS-01, QOS-11 | m0 = 9,970,705, others 0. Σs = `C` | Accepted. No round: 9,970,705 · 9,765 · 9,765 · 9,765 | m0 = 9,970,706: Σs = 10,000,001, rejected |
| W-QOS-08 | E | 6 | QOS-01, CTL-18 | m0 = x0 = `0xFFFFFFFF`, m1 = 20,000. A 32-bit Σs is 39,529 | Rejected | m0 = 20,000 |
| W-QOS-09 | C | 6 | QOS-01, QOS-02 | One bad entry, in queue 3 only: x = 9,764, or x = m − 1, or w = 0. Other entries new and valid | Rejected. All four queues keep the old policy | x = 9,765, x = m, w = 255 |
| W-QOS-10 | C | 6 | QOS-03, LNK-02, QOS-10 | Policy of W-QOS-07, LINK_RATE → 1,000,000 | From the next period: 997,072 · 976 · 976 · 976 | 5,000,000: 4,985,354 · 4,882 · 4,882 · 4,882 |
| W-QOS-11 | E | 6 | QOS-03 | `C` = 1,000,000, m = 600,000 and 500,000 | Reserves 544,381 · 453,666 · 976 · 976, sum 999,999 | m = 500,000 and 490,000: Σs = 991,952, no scaling |
| W-QOS-12 | E | 6 | QOS-04 | Q_BYTES +1,250,000 in 1,250 µs | `sent` = 8,000,000 | In 1,000 µs: 10,000,000. A 32-bit product would give 1,410,065 |
| W-QOS-13 | E | 6 | QOS-04 | Q_BYTES `0xFFFFFF00` → `0x00000100` in 1,000 µs | 512 bytes, `sent` = 4,096 | `0x100` → `0x300` |
| W-QOS-14 | E | 6 | QOS-04 | TIME_US `0xFFFFFF00` → `0x000002E8` | Elapsed 1,000 | Elapsed 0: period skipped, no rate write |
| W-QOS-15 | E | 6 | QOS-04, QOS-11 | Throttled with a = `0x80000000` (L1) | d = `0xFFFFFFFF` | a = `0x7FFFFFFF`: d = `0xFFFFFFFE` |
| W-QOS-16 | C | 6 | QOS-05 | Rates 9,765, 24,288, 24,295, 24,296, 10,000,000 | Q_BURST 3,036, 3,036, 3,036, 3,037, 1,250,000, written after its Q_RATE | Rate 24,289: 3,036, rounded down |
| W-QOS-17 | C | 6 | QOS-13, QOS-14 | From 9,765 · 3,000,000 · 5,990,235 · 1,000,000 to W-QOS-01 | Queues 1 and 2 before 0 and 3. In the order 1, 2, 0, 3 the sums are 8,754,882, 6,264,647, 10,000,000, 10,000,000. If queue 0 were first, the sum would be 13,735,353 | Reverse change: queue 0 first, sum 6,264,647, then the others |
| W-QOS-18 | C | 6 | QOS-13, QRC-04, QOS-10 | Three saturated queues have 3,333,334 · 3,333,333 · 3,333,333. Queue 0 (m = 2,000,000) starts between two periods and is not throttled | Sum 10,009,765 until the next allocation. Then d of queue 0 = m: 2,000,000 · 2,666,667 · 2,666,667 · 2,666,666 | m = 0: 9,765 · 3,330,079 · 3,330,078 · 3,330,078 |
| W-QOS-19 | E | 6 | QOS-02, SYS-02 | QOS_SET `[Q_RATE of queue 1 → Q_RATE of queue 2]` | This period uses the old policy for all queues, the next the new one for all | Request between two periods |
| W-QOS-20 | C | 6 | QOS-20 | P3 of the [plan](plan.md#performance), queue 0 returns 0, 1, 500, 999 µs after the tick (L9) | Q_RATE of queue 0 ≥ 2,000,000 after the second allocation | Queue 0 returns with one frame per ms: no such demand |
| W-QOS-21 | C | 6 | QOS-21 | P1 to P5, 8 seeds (L9) | Error ≤ 500,000 in every window | ±20%, and m = 9,000,000 with a load of 80,000 in one burst per ms: reported, no verdict |
| W-QOS-22 | C | 6 | QOS-22 | P1 to P4, 8 seeds (L9) | Total ≥ 8,700,000 in every window | P5: excluded, no uncapped saturated queue |
| W-QOS-23 | E | 6 | QOS-13, QOS-14 | All four TX queues start at once after a reset | Q_RATE 9,765 each at START. The sum never exceeds `C` afterwards | One queue starts |
| W-QOS-24 | E | 6 | QOS-13, LNK-02 | LINK_RATE drops to 1,000,000 `[read of LINK_RATE → first Q_RATE write]` | This period still uses 10,000,000. The next one sums to at most 1,000,000 | Drop before the read |
| W-QOS-25 | E | 6 | QOS-20, DEV-08 | Rate 9,765, one 1,518-byte frame waits for 1,243.6, longer than a period. No completion in that period | Q_THROTTLED reads 1 in both periods. d = 19,530, then the rate grows | Queue empty: d = 0, rate 9,765 |

## Loop and events

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-LOP-01 | C | 1 | LOP-01 | Bits 0, 1, 2, 3, 4, 6, 7 set at once after a clear start | Served in the order 0, 1, 2, 3, 4, 6, 7, one per pass | HOST raised again after pass 2: served next |
| W-LOP-02 | C | 1 | LOP-02 | All eight events stay pending for 32 passes after a start (L1, and L3 with a model that raises bits again) | FATAL is served 24 times by priority. Passes 4, 8, … 32 serve events 0, 1, 2, 3, 4, 5, 6, 7 | Seven events: each within 28 passes. After a clear start only QUEUE and LINK pending: pass 12 serves QUEUE, pass 16 LINK |
| W-LOP-13 | E | X | LOP-02 | Nine events pending with FLASH (L1) | Each served within 36 passes | Eight events: 32 |
| W-LOP-14 | C | 1 | LOP-05, DEV-04 | Drop the hardware bit of FATAL, HOST, QUEUE, CTRL, TABLE, MBOX, LINK, one per run | The event is served within 15 ms of the loss, without its hardware bit. For LINK, HOST_STATUS follows | Bit not dropped: served in the next free pass |
| W-LOP-15 | E | 6 | LOP-04, LOP-03 | Hardware frozen as in W-LOP-04: QOS_SET with its record commit, one allocation period, start of 9 queues | ≤ 256 accesses in each handler | One STATS_GET |
| W-LOP-16 | E | 1 | TRC-01, DEV-05 | One HOST, one LINK, one TIMER and one TABLE event | Trace records 2 with 1 and 7 only. Each has the TIME_US of its pass | No event: no record |
| W-LOP-17 | C | 1 | LOP-05, DEV-04 | Each input of the sweep changes alone, and its hardware bit is dropped, one per run: LINK_RATE, RESET_REQ, Q_HOST of queues 1 to 7. Then levels that go back: link up, queue 0 disabled, old generation released | The event is served within 15 ms of the loss, and its handler reads the new value | Bit not dropped: served in the next pass |
| W-LOP-18 | C | 1 | LOP-05, DEV-01 | The sweep timer fires inside a TIMER pass with nothing due, `[TIME_US read → clear]` | The pass arms the timer again. The sweep comes with the next pass, and the later ones 10 ms apart | A TIMER pass 5 ms before the sweep is due |
| W-LOP-19 | C | 3 | LOP-05, DEV-04 | Each pair of events other than TIMER is lost at the same moment | Both are served within 15 ms | One lost: W-LOP-14 |
| W-LOP-03 | C | 1 | LOP-02, LOP-06 | QUEUE pending in every pass and MBOX raised again after each service | Sweep runs, watchdog fed, no restart for 1 s | Idle: same |
| W-LOP-04 | C | 2 | LOP-03, LOP-04 | Hardware frozen during a pass: no DMA, no time event. Cases W-CTL-05, W-CTL-07, W-CTL-14 | The pass ends. No register is read in a loop. ≤ 256 accesses | Empty pass |
| W-LOP-05 | C | 2 | LOP-04, STA-02 | W-LOP-04, every control command and the start sequence in RV32 with its normal options and an instruction counter (R). W-LOP-15 from stage 6 on | Cost of each pass at most 100 µs, of the start sequence at most 10 ms | Idle pass |
| W-LOP-06 | C | 4 | LOP-05, HLT-01 | Drop the hardware bit of FATAL, HOST, QUEUE, CTRL, TABLE, MBOX, LINK, one per run | LOST_EVENT with this bit within 15 ms, then normal service | The level changes again before the sweep: served, no LOST_EVENT |
| W-LOP-07 | C | 1 | LOP-06, HLT-01 | Lose one TIMER event at t0. The host toggles an enable in every pass while DRIVER_OK is clear, so no deadline arms the timer | No WDOG_FEED from 50 ms after the last sweep. CPU restart within 155 ms, START_CAUSE 1 | TIMER event not lost: sweeps continue, no restart |
| W-LOP-08 | C | 1 | DEV-01 | TIME_US `0xFFFFFFF0`, TIMER_CMP `0x10`, arm (L2) | Fires once at TIME_US = `0x10`, then disarmed | TIMER_CMP = now − 1: fires on arming |
| W-LOP-09 | E | 1 | DEV-01 | TIME_US 1,000, TIMER_CMP `0x800003E7` and `0x800003E8` (L2) | Difference −2,147,483,647 and −2,147,483,648: not fired | `0x800003E9`: difference 2,147,483,647, fires at once |
| W-LOP-10 | C | 3 | LOP-05, LOP-06, QRC-01, QOS-04 | Start with TIME_US = `0xFFFFD8F0` (10 ms before the wrap). A queue enters STOPPING 5 ms before the wrap with a stuck chain | Sweeps stay 10 ms apart. ABORT 20 ms after STOPPING, not at the wrap | TIME_US 0 |
| W-LOP-11 | E | 1 | DEV-05, DEV-06 | Every handler, all runs | The write of a pending bit precedes the first read of its level | Sweep: level first, then the pending bit |
| W-LOP-12 | E | 3 | LOP-05, LOP-06, QRC-02 | 100 s of idle time, all rings with posted RX buffers | 10,000 sweeps, no fault event, no queue command | Sweep delayed by a full handler: no fault |

## Health

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-HLT-01 | E | 4 | HLT-01, SYS-04 | Handler with device accesses loops forever at t0 (injected). RV32: loop without a device access | Restart 100 ms after the last feed, or after 1,000,000 instructions. START_CAUSE 1, ABNORMAL_START with argument 1 | Loop of 90 ms: no restart |
| W-HLT-02 | C | 4 | HLT-01, TRC-01 | Failed internal check. RV32: illegal instruction | PANIC write, START_CAUSE 3, panic record, ABNORMAL_START with argument 3 | Injected restart with cause 2: no ABNORMAL_START |
| W-HLT-03 | C | 4 | HLT-04 | Watchdog starts at TIME_S 100, 104, 109 | Third start: record with times 109, 104, 100, count 3, failed flag 1, FW_STATE 2, HOST_STATUS 0, one configuration notification, FAILED | 100, 104, 110: difference 10, FW_STATE 1 |
| W-HLT-04 | E | 4 | HLT-04 | First abnormal start of a new device at TIME_S 3 | FW_STATE 1. The unused times are 0 and do not count | Second at TIME_S 5: FW_STATE 1 |
| W-HLT-05 | C | 6 | HLT-06, LNK-01 | In the failed state: VLAN_ADD, reset, stop, HELLO, link change, 5 periods | All answered. HOST_STATUS stays 0. After the first pass Q_RATE is written only at a LINK event, after an accepted QOS_SET and before START and RESUME | Normal state: HOST_STATUS follows the link |
| W-HLT-06 | C | 4 | HLT-02 | 9 queues enter ERROR between two passes | At most 4 QUEUE_ERROR events per pass, 9 in total | 4 queues: one pass |
| W-HLT-07 | E | 4 | HLT-03, HLT-01, DEV-04 | Host causes R11 and R13 100 times each | No MISUSE event, sweeps, no restart. ERR_STICKY ends at 0 | Injected in firmware, one per run: COMMIT without BEGIN, RESET_DONE without a request, CC_DONE for an empty slot, MB_DONE without a request. One MISUSE event with argument 2, 4, 8, 16 |
| W-HLT-08 | C | 4 | HLT-01, EVT-01 | One of each fault of the health table, in one run | Event type, argument and fault counter equal the event table. No other counter moves | Same run without faults: all counters unchanged |
| W-HLT-09 | C | 4 | HLT-05, HLT-04 | Watchdog starts at 1, 2, 3 and 20 s | FW_STATE 2 at the third and at the fourth start. One FAILED event in total | Starts at 1, 2 and 20 s: FW_STATE 1 |
| W-HLT-10 | E | 6 | HLT-05, MBX-07, SYS-01 | Failed state, RESTART. Watchdog restart `[record valid → SW_RESTART]` | FW_STATE 1 after this restart. The retry returns the stored OK | Restart before the record is valid: still failed, the retry runs the command |
| W-HLT-11 | E | 4 | HLT-04 | Watchdog starts at 100, 104, 111, 113 | FW_STATE 1, 1, 1, 2: only the newest and the third newest count | Fourth start at 114: FW_STATE 1 |
| W-HLT-12 | C | 6 | HLT-05, HLT-04 | Watchdog starts at 1, 2 and 3 s. RESTART at 4 s. Watchdog start at 5 s | Record after RESTART: flag 0, times 0, number 0. At 5 s: number 1, FW_STATE 1. If the number stayed 3, the unused time 0 would count and 5 − 0 is below 10 | Two more watchdog starts at 6 and 7 s: FW_STATE 2 |
| W-HLT-13 | E | 6 | HLT-06, QRC-04 | Policy X, `C` 10,000,000. Entry into the failed state, then a stop and start of queue 1 | First pass writes 2,500,000 · 2,500,000 · 2,500,000 · 1,000,000. Queue 1 starts with 2,500,000 | Normal state: START with 9,765 |

## Static and structure (L0)

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-FWK-01 | C | 1 | FWK-01 | Symbol table of all firmware objects | One writable object, the state structure. No `.data` | Constant tables in `.rodata` |
| W-FWK-02 | E | 1 | FWK-02 | Lint on `hal` calls. Address constants outside `hal` | No statement with two calls. No device address outside `hal` | Two statements |
| W-FWK-03 | C | 1 | FWK-03 | Call graph and undefined symbols of the native firmware objects, from stage 7 on also of the RV32 image | No cycle, no indirect call without a listed target set, no allocator symbol | Bounded loops |
| W-FWK-04 | C | 1 | FWK-04 | Include and call graph of the firmware modules | Every edge leads to a module higher in the module table | A call from `health` to `queue` |

## Image update extension (RV32)

| ID | Set | Stage | Rules | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- | --- | --- | --- |
| W-UPD-01 | C | X | UPD-02 | Header `57 46 49 4e 01 00 01 00 01 00 00 00 10 00 00 00 00 00 02 00 31 43 49 4e 88 e2 ce ce fc b6 36 2f` and 32 zero bytes. Payload `00` to `0f` | IMG_BEGIN accepted | One header bit changed: E_IMAGE. `hw_id` changed with a new `header_crc`: E_COMPAT |
| W-UPD-02 | E | X | UPD-02 | Payload length 0, 6, 65,476 | E_IMAGE | 4 and 65,472 |
| W-UPD-03 | E | X | UPD-03 | Offsets 0, 128, 128 with a new `seq`, 256 | OK, OK, E_ARG, OK | The same request repeated with the same `seq`: stored reply, no flash command |
| W-UPD-04 | C | X | UPD-01, UPD-03 | 128 bytes at payload offset 128: bank bytes 192 to 319 cross the page at 256 | Two program operations of 64 bytes. ERR_STICKY bit 5 clear | Offset 0: bank bytes 64 to 191, one operation |
| W-UPD-05 | C | X | UPD-04, UPD-11 | Power loss after each flash operation of a full session, 20 seeds each | The old bank starts. The new header is absent until the payload check passed | IMG_VERIFY with 4 bytes missing: E_ARG |
| W-UPD-06 | E | X | UPD-12, UPD-11 | IMG_ACTIVATE from bank 0. Power loss in erase, program and `crc` of the record `01 00 00 00 00 01 00 00 c0 b5 4a a8` | Before the record is valid bank 0 starts, afterwards bank 1 | No power loss: bank 1, attempts `0xFFFFFFFE` |
| W-UPD-07 | E | X | UPD-10, SYS-04 | New image never reaches FW_STATE 1 and hangs | Bank 1 starts twice with BOOT_BANK `0x101`, each time ended by the watchdog. Attempts `0xFFFFFFFC`, a record without pending bank, then bank 0 with BOOT_BANK `0x100` and FW_STATE 1. TX rates unchanged | Image confirmed in the second attempt: stays |
| W-UPD-08 | C | X | UPD-05 | Restart after the boot record is valid and before the reply. Client repeats IMG_ACTIVATE | OK, no second boot record. Same for IMG_CONFIRM | Another `payload_crc` in VERIFIED: E_ARG. Any in IDLE: E_STATE |
| W-UPD-09 | E | X | UPD-01, UPD-11 | Record names bank 0, bank 0 is corrupt, bank 1 runs. IMG_BEGIN | Erase only in `0x10000` to `0x1FFFF` | Bank 0 runs: erase in `0x20000` to `0x2FFFF` |
| W-UPD-10 | C | X | UPD-13, SYS-03, UPD-10 | Policy X and dirty settings. The trial image works, feeds the watchdog and is never confirmed | START_CAUSE 1 at 30 s and at 60 s of trial, then bank 0. Policy and bank equal at every start. No queue command, no notification | Confirmed at 29 s: timer stopped, no return |
| W-UPD-11 | E | X | UPD-12, UPD-05 | IMG_CONFIRM of bank 1 | Record `02 00 00 00 01 ff 00 00 9c 8b 23 21` | Record 1 stays readable until record 2 is valid |
| W-UPD-12 | C | X | UPD-10, UPD-12, UPD-11 | Bank 0 is corrupt, bank 1 runs by fallback. A broken image that passes its checksum is loaded into bank 0 and never activated. Restart | Boot step 4 had written a record with bank 1 active, so bank 1 starts | Valid bank 0 from the beginning: bank 0 starts |
| W-UPD-13 | C | X | UPD-11, UPD-12 | Restart after one FL_DATA write of `0x12345678` during IMG_WRITE. A bank is pending | The buffer is empty at the CPU start. `attempts` becomes `0xFFFFFFFE` | No FL_DATA before the restart |
| W-UPD-14 | E | X | UPD-11 | CPU restart 500 into a sector erase | The boot stage waits until the flash is not busy. ERR_STICKY bit 5 stays 0 | Flash idle: no wait |
| W-UPD-15 | E | X | UPD-01, UPD-03 | Flash operation fails in RECEIVING (injected) | State IDLE, last failure 1. The next IMG_WRITE gives E_STATE | Payload with a wrong checksum: IDLE after CHECKING, last failure 2 |
| W-UPD-16 | E | X | UPD-03 | 128 bytes `ff` at offset 0, then other bytes at offset 0 with a new `seq` | E_ARG: the offset counter decides, not the flash content | Offset 128: OK |
| W-UPD-17 | E | X | UPD-10, HLT-04, UPD-13 | Two watchdog starts of bank 0, 4 and 5 s before the activation of a hanging image | Trial starts and the return report ABNORMAL_START but add no start time. Bank 0 reaches FW_STATE 1, link shown up | A third watchdog start of bank 0 within the 10 s and without a trial: FW_STATE 2 |
| W-UPD-18 | E | X | UPD-05 | IMG_CONFIRM with the `payload_crc` of the running, confirmed image in RECEIVING and in VERIFIED | OK, session state and flash unchanged | Another `payload_crc`: E_ARG |
| W-UPD-19 | C | X | UPD-06, LOP-05 | IMG_ACTIVATE. Erase 1,000, two programs of 100 each | MB_STATE stays FULL until the record is valid, then reply, then restart. The sweep during the commit reports no LOST_EVENT. A VLAN_ADD is served meanwhile | IMG_CONFIRM: same, reply without a restart |
| W-UPD-20 | E | X | UPD-05, SYS-02 | CPU restart during the erase of IMG_ACTIVATE. The request is still in the slot | Bank 0 runs in IDLE and answers E_STATE. No pending record. The client starts again with IMG_BEGIN | Restart after the record is valid: OK |
| W-UPD-21 | E | X | UPD-01, UPD-03 | IMG_BEGIN while FL_STATE is busy, scripted in a unit test | E_BUSY with the retry flag, `seq` free. The same request when it is idle: accepted | Flash idle: accepted |
| W-UPD-22 | C | X | UPD-14 | Valid image with a payload of 65,472 bytes. CPU restart in the middle of the copy | The CPU starts at `0x00010000` again. At the jump to `0x80000000` all payload bytes in RAM equal the flash | Payload of 4 bytes |
