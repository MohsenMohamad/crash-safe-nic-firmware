# Stage 2: frozen expectations

Literal stimuli and expected entries for the rows of [stage
2](../handoff/stage-2-verification.md#scope), worked out from the
[specification](../spec/README.md) before the firmware and the device model of this
stage existed. The rows themselves are in [witnesses](witnesses.md) and
[detectors](detectors.md). A later change of a value names its cause and a rule. The
notation and the values of [stage 1](stage-1.md) hold here too.

## Limits of the stimuli

A stimulus outside these limits is a mistake of the test, and no firmware can be
judged by it. Self-tests hold every frozen stimulus against the limits, and CHK-REG
rejects a level that cannot exist. The limits of [stage
1](stage-1.md#limits-of-the-stimuli) hold for the calls that are not named here.

| Stimulus | Limit | From | Used here |
| --- | --- | --- | --- |
| `post_command`, size | 2 bytes or more. Above 4,096 only the first 4,096 are in the window, and TRUNCATED is set | RNG-16, CTL-13, [window](../spec/device-interface.md#control-command-window) | 2 to 4,102 |
| `post_command`, state | Slot empty. The host posts the next command after CC_DONE | DEV-07: the control queue has one chain in flight | One at a time |
| `set_driver_ok` | A subset of the offered features with VERSION_1, CTRL_VQ and MQ. DRIVER_OK clear, no reset requested | HIF-01, HIF-03, [HOST_STATE](../spec/device-interface.md#global-registers) | All, or all without one of bits 18, 19, 23, 53, 60. Once after each power-on |
| `receive`, bytes | 0 to 65,535. Outside 14 to 1,518 the frame is dropped with LENGTH | [Packet accounting](../spec/behavior.md#packet-accounting), `interface/testbench.hpp` | 0 to 1,519 |
| `receive`, arrival | Not before now | `interface/testbench.hpp` | Now, or a time that a first run has shown |
| `receive`, classification | 0 to 200 µs, small profile 0 to 4 µs. The packet then holds its generation as a real one does until its delivery | [DMA latency](../spec/behavior.md#parameters) | 0, 200 µs. One case of 20 ms, see below |
| `set_link` | Down, or up with 1,000,000 kbit/s or more | [Parameters](../spec/behavior.md#parameters) | Down, up at the old rate |
| `read_config` | At any time | CTL-14 | Before and after each access |
| `hold_old_generation` | On only between passes and without an open transaction | `interface/testbench.hpp` | Between passes |
| `raise_event` | Events 0 to 7. QUEUE is raised through a queue | [Events](../spec/device-interface.md#events) | 3, 4 |
| `lose_next` | Events 0 to 7. A loss of TIMER ends in a CPU restart | [Events](../spec/device-interface.md#events), HLT-01 | 4, 7 |
| `PowerOn.hw_caps` | Any value. The device keeps the sizes of its profile, so a legal value has its `P` | [Start](../spec/firmware.md#start), `interface/testbench.hpp` | `P` 0, 4 and 5, 15 to 17 and 31 to 33 entries |
| `PowerOn.tbl_gen`, `cc_seq` | Any value | [Settings bank](../spec/device-interface.md#settings-bank) | 0, 6, `0xFFFF`, `0xFFFFFFFF` |
| `Device::write`, L2 | A listed offset, aligned. Settings values that no command allows are stored without complaint | [Device interface](../spec/device-interface.md) | Listed offsets |

The case of 20 ms stands for a DMA operation that does not end in its normal time. The
10 ms of CCX-04 do not hold for it. They count from the moment at which the old
generation is gone.

A status byte other than 0 and 1 cannot come from legal firmware. No row uses one.

## Values

| Item | Value | From |
| --- | --- | --- |
| All features | High `0x10200001`, low `0x00CF0020` | [Offered features](../spec/host-interface.md#offered-features) |
| Without CTRL_RX, CTRL_VLAN, CTRL_MAC_ADDR | Low `0x00CB0020`, `0x00C70020`, `0x004F0020` | Bits 18, 19, 23 |
| Without NOTF_COAL, RSS | High `0x10000001`, `0x00200001` | Bits 53, 60 are bits 21, 28 there |
| CC_STATE | `len` · 2^16 + 1, and + 2 if truncated | A command of 4 bytes: `0x00040001`. One of 4,102 bytes: `0x10000003` |
| CC_DONE | Status · 2^16 + low half of CC_SEQ | First command: `0x00000001` for OK, `0x00010001` for ERR |
| Trace record 4 | `0x0000FF04` + class · 2^24 + command · 2^16 | VLAN_ADD 2/0: `0x0200FF04`. RSS_CONFIG 4/1: `0x0401FF04`. 255/255: `0xFFFFFF04` |
| Trace record 5 | `0x0000FF05`, `0x0001FF05` | OK, ERR |
| Configuration space, D and link up | `0x43494E02`, `0x00010100`, `0x00000004`, `0xFFFFFFFF`, `0x008028FF`, `0x0000003F`. Small profile: third word `0x00000002` | [Layout](../spec/host-interface.md#configuration-space) |
| The same with A | `0x33221102`, `0x00015544`, then as above | |
| Drops | LENGTH `0x102`, LINK `0x103`, MODE `0x104`, VLAN `0x105` | `DROP_BASE` + number of the counter |

Addresses:

| Name | Bytes | Words of a filter entry |
| --- | --- | --- |
| D | `02 4e 49 43 00 01` | `0x43494E02`, `0x00000100` |
| A = U(0) | `02 11 22 33 44 55` | `0x33221102`, `0x00005544` |
| B | `02 aa bb cc dd ee` | `0xCCBBAA02`, `0x0000EEDD` |
| U(`i`) | `02 11 22 33`, then `0x4455` + `i` with the high byte first | U(15): `0x33221102`, `0x00006444` |
| M(`i`) | `01 00 5e 00`, then `0x0001` + `i` with the high byte first | M(0): `0x005E0001`, `0x00000100`. M(31): `0x005E0001`, `0x00002000` |

Reset values of the bank: PAIRS 1, MAC words `0x43494E02` and `0x00000100`, everything
else that is a setting 0.

## Commands

Short commands are written out in the rows. `len` includes class and command. The long
ones have a rule, and a CRC-32 over all their bytes shows that a test sends the same.

`MT(nu, nm)` is `01 00`, `nu` in 4 bytes, U(0) to U(`nu` − 1), `nm` in 4 bytes, M(0) to
M(`nm` − 1).

| Command | `len` | CRC-32 |
| --- | ---: | --- |
| MT(16, 32) | 298 | `0x2C0B22F0` |
| MT(17, 32) | 304 | `0x5BB1C405` |
| MT(2, 2) | 34 | `0x0A46A9B7` |
| MT(3, 2) | 40 | `0xDEB1FFF7` |
| MT(0, 32) | 202 | `0x3A7211EE` |
| MT(0, 33) | 208 | `0x2BF54AEF` |
| MT(50, 32) | 502 | `0xBD2119D5` |
| MT(51, 32) | 508 | `0xE0FF2BA4` |
| MT(52, 32) | 514 | `0x4BD3E376` |
| MT(51, 0) | 316 | `0xA8510BE8` |
| MT(681, 0) | 4,096 | `0x50D1355A` |
| MT(682, 0) | 4,102 | `0xED9792D3` |

`R` is the RSS_CONFIG `04 01`, types `3f 00 00 00`, mask `7f 00`, unclassified `00 00`,
128 entries `i` mod 4 of 2 bytes, `max_tx_vq` `04 00`, key length `28`, the [Microsoft
example key](../spec/host-interface.md#rss_config). The others differ from it as named.
*Wide* has unclassified 1 and entry `i` = (`i` div 8) mod 4.

| Command | `len` | CRC-32 |
| --- | ---: | --- |
| R | 309 | `0xF2690772` |
| R, mask 0, entry 0 is 2 | 55 | `0x37E4FF6E` |
| R, mask 1 | 57 | `0xB30D2201` |
| R, mask 63 | 181 | `0xCAF25CDD` |
| R, mask 2, 3 entries | 59 | `0x0D6434E6` |
| R, mask 128, 129 entries | 311 | `0x561D6752` |
| R, mask 255, 256 entries | 565 | `0xC5F5B49E` |
| R, mask 65,535, no entry | 53 | `0xE95BB705` |
| R, `max_tx_vq` 2 | 309 | `0xBB703729` |
| R, `max_tx_vq` 2, entry 127 is 4 | 309 | `0x6770E24F` |
| R, types `0x40` | 309 | `0xC3D5961B` |
| R, unclassified 4 | 309 | `0x7357DB41` |
| R, `max_tx_vq` 0 | 309 | `0x3557DADF` |
| R, `max_tx_vq` 5 | 309 | `0xB57AF189` |
| R, key length 39, last key byte left out | 308 | `0x84233E27` |
| R, key length 41, `00` behind the key | 310 | `0xCDC21274` |
| R, unclassified 3, `max_tx_vq` 1 | 309 | `0x6448B4A1` |
| R, all entries 1 | 309 | `0xF3E5D707` |
| R, all entries 0 | 309 | `0x0684971E` |
| R, key `01 02 … 28` | 309 | `0x80419DE6` |
| R, entry `i` div 32 | 309 | `0x71FE88AE` |
| Wide | 309 | `0x3958E289` |

Length arithmetic: 2 + 8 + 2 · `T` + 2 + 1 + 40 = 53 + 2 · `T`.

The bank after R: `0x018` = `0x00007F01`, `0x01C` = `0x3F`, `0x020` = `0xDA565A6D`,
`0x044` = `0xFA01ACBE`, each word from `0x100` to `0x17C` = `0x03020100`, PAIRS unchanged.

## Frames

The source address is `02 00 00 00 00 99` and the destination D, unless a row differs.
IP and TCP checksums are 0, because the device examines none.

F3 as TCP, 60 bytes, of which the packet has 40:

```text
02 4e 49 43 00 01  02 00 00 00 00 99  08 00
45 00 00 28 00 01 00 00 40 06 00 00  26 1b cd 1e  d1 8e a3 06
bc 64 08 a9  00 00 00 00 00 00 00 00 50 02 ff ff 00 00 00 00  00 00 00 00 00 00
```

F6 as TCP, 74 bytes:

```text
02 4e 49 43 00 01  02 00 00 00 00 99  86 dd
60 00 00 00 00 14 06 40  3f fe 25 01 02 00 1f ff 00 00 00 00 00 00 00 07
3f fe 25 01 02 00 00 03 00 00 00 00 00 00 00 01
0a ea 06 e6  00 00 00 00 00 00 00 00 50 02 ff ff 00 00 00 00
```

As UDP, byte 23 (F6: byte 20) is `11`. *Protocol 1* has `01` there. F1, F2 and F4 have
their own addresses and ports in the same places. A tag is `81 00` and two bytes in
front of the type. The hash values of all flows are in the
[conventions](witnesses.md#conventions).

With another key, `01 02 … 28`, the port hashes of F1, F2, F3, F4 and F6 are `0x393A1EE5`,
`0x89869808`, `0xDDB2B270`, `0x731569F9` and `0xB82E0B7F`: index 101, 8, 112, 121, 127.

## One command

Every row that sends a command shows this sequence, and all checks judge it. Reads of
the slot, of the generations and of the window may be more.

| Part | Expected |
| --- | --- |
| CTRL pass | EV_PENDING := `0x08`, then CC_STATE and CC_SEQ, trace record 4, each word of the window at most once |
| OK | TBL_CTL := 1, edits, TBL_CTL := 2, TBL_OLDEST. If it equals TBL_GEN: CC_DONE with status 0, trace record 5. TBL_GEN + 1 |
| ERR | CC_DONE with status 1, trace record 5. No write to TBL_CTL or to the settings window |
| After it | CTRL is pending again, because the slot became empty. The next pass reads CC_STATE = 0 |
| No frame held | CC_DONE in the same pass as BEGIN |

## Witnesses

Each row starts in the clear state with DRIVER_OK and all features, at `S` + 1 ms. *Pair*
is the value of `classify_end`. Virtqueue 2`p` belongs to pair `p`. A bank that a row
does not name is as before it.

### Commands of the driver

| Row | Bytes | Expected | Neighbor |
| --- | --- | --- | --- |
| W-CTL-01 | The 28 bytes of the row, twice | OK twice. RX_MODE 0, counts 1 and 2, `0x400` = `0x33221102`, `0x404` = `0x5544`, `0x480` = `0x00003333`, `0x484` = `0x0100`, `0x488` = `0x005E0001`, `0x48C` = `0x0100` | The first 27 bytes, and 28 bytes with `00` behind them: ERR |
| W-CTL-02 to 04 | W-CTL-01 with bytes 2 to 5 `56 55 55 55`; bytes 12 to 15 `02 00 00 80`; bytes 2 to 5 `01 00 00 80` | ERR each. TBL_GEN unchanged | W-CTL-01 |
| W-CTL-05 | MT(16, 32). Small: MT(2, 2) | Counts 16 and 32, RX_MODE 0, all entries. Small: 2 and 2 | MT(17, 32): counts 0 and 32, RX_MODE `0x4`. Small, MT(3, 2): 0 and 2, `0x4` |
| W-CTL-06 | MT(0, 33), then a frame to A | OK. Counts 0 and 0, RX_MODE `0x8`. MODE | MT(0, 32): counts 0 and 32, RX_MODE 0 |
| W-CTL-07 | MT(50, 32), MT(51, 32), MT(52, 32) | Counts 0 and 32, RX_MODE `0x4`, 32 entries. No window word twice | MT(16, 32) |
| W-CTL-08 | MT(681, 0): CC_STATE `0x10000001` | OK. RX_MODE `0x4`, counts 0 | MT(682, 0): CC_STATE `0x10000003`, OK, RX_MODE `0xC`. The same length with counts 1 and 0, and with counts `0xFFFFFFFF`: OK, `0xC` |
| W-CTL-09 | `02 00 05 00` and 4,093 bytes `00` | ERR | `02 00 05 00`: word 0 of the VLAN filter is `0x20` |
| W-CTL-10 | `00 00 00`, `00 00 01`, `00 00 02`, `00 00 ff`, `00 00`, `00 00 01 00`. With `00 01` the same | OK, OK, ERR, ERR, ERR, ERR. RX_MODE 0, `0x1`. ALLMULTI: `0x2` in addition | The two OK cases |
| W-CTL-11 | `02 00 00 00`, `02 00 21 00`, `02 00 ff 0f`, `02 00 21 00`, `02 01 22 00` | OK five times. `0x200` = 1, `0x204` = 2, `0x3FC` = `0x80000000` | `02 00 00 10`, `02 00 ff ff`: ERR |
| W-CTL-12 | `01 01` and A. `read_config` before each access | First two words D before COMMIT and A from there on. The first read with A comes before CC_DONE | `01 01 01 00 5e 00 00 01`: ERR, words of D |
| W-CTL-13 | `04 00` and `01 00`, `04 00`, `00 00`, `05 00`, `00 01`. Small: 2 and 3 for 4 and 5 | OK, OK, ERR, ERR, ERR. PAIRS 1, then 4 | `02 00`: PAIRS 2 |
| W-CTL-14 | R | OK, bank as above | R without the last byte, and with `00` behind it: ERR |
| W-CTL-15 | R with mask 0, 1, 63, 127, each followed by F3 as TCP | OK. Pairs 2, 1, 3, 3 | Mask 2, 128, 255, 65,535: ERR |
| W-CTL-16 | `04 00 04 00`, R with `max_tx_vq` 2, F3 as TCP | OK. PAIRS 4, pair 3 | PAIRS 1 before it: OK, PAIRS 1, pair 3. Entry 127 is 4: ERR |
| W-CTL-17 | R with types `0x40`, `0x100`, `0x80000000`, unclassified 4, `max_tx_vq` 0 and 5, key length 39 and 41 | ERR eight times | R, and R with unclassified 3 and `max_tx_vq` 1: OK |
| W-CTL-18 | `04 00 04 00`, R with all entries 1, F3 as TCP, `04 00 04 00`, F3 | Pair 1, then RSS bit 0 is 0 and pair 3 | `04 00 05 00` for the second one: ERR, pair 1 |
| W-CTL-19 | R, then F1, F2, F3, F6 as TCP | Pairs 0, 2, 3, 1 | F1 with both ends exchanged: pair 2 |
| W-CTL-20 | R with unclassified 3 and types `0x02`, `0x01`, 0, each followed by F3 and F4 as TCP | Pairs 3 2, 2 1, 3 3 | Types `0x02`, F4 as UDP: pair 3 |
| W-CTL-21 | R, F3 as UDP | Pair 3 | Types `0x3B`: pair 2 |
| W-CTL-22 | One power-on for each missing feature. `00 00 01`, `00 01 01`, W-CTL-01. `02 00 05 00`, `02 01 05 00`. `01 01` and A. `06 00` and `06 01` with `07 00 00 00 5a 00 00 00`. R. L1: `04 00 02 00` without MQ through `ctrl_validate` | ERR each | All features: OK each |
| W-CTL-23 | `00 02`, `01 02`, `02 02`, `03 00`, `04 02`, `06 02`, `ff ff`, each alone and with 8 bytes `00` | ERR 14 times | `06 01` with 8 bytes `00`: OK |
| W-CTL-25 | `06 00 09 00 00 00 0b 00 00 00`, `06 01 07 00 00 00 5a 00 00 00`, PAIRS 1 | `0x060`, `0x070`, `0x080`, `0x090` = 7 and the word behind each = 90. `0x068`, `0x078`, `0x088`, `0x098` = 9 and 11 | 7 and 9 bytes of data: ERR |
| W-CTL-26 | The 10 commands of W-CTL-22, each twice, then `04 00 00 00` twice | Equal status, equal bank | `02 00 05 00`, `02 00 00 10`, `02 00 06 00`: OK, ERR, OK. `0x200` = `0x60` |
| W-CTL-27 | `04 00 0n 00` for `n` 4, 3, 2, 1, each followed by F1, F2, F3, F4, F6 as TCP | Pairs 0 2 3 2 1, 1 1 2 0 0, 0 0 1 0 1, 0 0 0 0 0 | R with key `01 02 … 28`: 1 0 0 1 3. `04 00 04 00` then: 0 2 3 2 1 |
| W-CTL-28 | VLAN 5 in the filter, R, F3 as TCP: (a) tag `00 05`, 64 bytes. (b) byte 14 `46`, total length 44, options `01 01 01 01`. (c) flags `20 00`. (d) `00 01`. (e) the first 36 bytes, and 60 bytes with total length 22 | Pairs 3, 3, 2, 2, 2 and 2 | F3 as TCP: pair 3 |
| W-CTL-29 | R with entry `i` div 32. F6 with next header 0, payload length 28 and `06 00 01 04 00 00 00 00` before TCP, 82 bytes | Pair 2 | F6 as TCP: pair 1 |
| W-CTL-30 | PAIRS 4. `ff ff ff ff ff ff`, source, `08 06`, 46 bytes `00`. F3 with protocol 1 | Pairs 0 and 2 | *Wide*, RSS on: pairs 1 and 2 |
| W-CTL-31 | MT(2, 2), then MT(682, 0) | Counts 0 and 0, RX_MODE `0xC` | Without CTRL_RX: ERR, RX_MODE 0 |
| W-CTL-32 | `01 01` with 5 and 7 bytes of A, A `00`. `02 00`, `02 01`, `04 00` with `01` and `01 00 00`. `06 00` with 7 and 9 bytes `00` | ERR 10 times | The right lengths: OK |
| W-CTL-33 | `02 00 05 10`, `02 01 05 10`, `04 00 01 01`. R with entry 127 `00 01`, unclassified `00 01`, `max_tx_vq` `01 01`, and with one entry and mask `00 01` | ERR seven times | The same with the high byte 0: OK |
| W-CTL-34 | MT(51, 0) without its last byte and with `00` behind it. MT(52, 32) the same way. MT(681, 0) with bytes 2 to 5 `aa 02 00 00` and `ff ff ff ff` | ERR six times | MT(51, 0), MT(52, 32): OK |
| W-CTL-35 | MT(17, 33), `00 00 01`, `00 01 01`. Then `00 00 00`, `00 01 00`, MT(0, 33), MT(0, 0) | RX_MODE `0xF`, then `0xE`, `0xC`, `0x8`, `0x0` | `00 00 01`: `0x1` |
| W-CTL-38 | CC_SEQ `0xFFFF`, `0xFFFFFFFF`: `02 00 05 00`, `ff ff` | CC_SEQ `0x10000`, `0x10001` and 0, 1. CC_DONE `0x00000000`, `0x00010001` | CC_SEQ 0: `0x00000001`, `0x00010002` |
| W-CTL-39 | VLAN_ADD 32, 33, 34, 65. `02 01 21 00`, `02 01 00 10` | `0x204` = `0x7`, then `0x5`. `0x208` = `0x2`. OK, ERR | `02 00 21 00`: `0x7` |
| W-CTL-40 | PAIRS 1. `06 00 04 03 02 01 ff ff ff ff`, `06 01 08 07 06 05 01 00 00 80` | TX words `0x01020304`, `0xFFFFFFFF`. RX words `0x05060708`, `0x80000001` | Both with 8 bytes `00`: all 0 |

W-CTL-33 is needed beside W-CTL-13: the low byte of 256 is 0, and a comparison of 8 bits
rejects it as well.

### Settings and frames

*COMMIT* here is the time of its access. The tests take it from a first run without the
frame, which has the same record up to there (BEH-02).

| Row | Stimulus | Expected | Neighbor |
| --- | --- | --- | --- |
| W-SET-01 | VLAN 5, list {A}. MAC_TABLE_SET {B}: `01 00 01 00 00 00`, B, `00 00 00 00`. F3 with tag 5 to A and to B, 100 ns before COMMIT and 100 ns after it | Before: pair 0, MODE. After: MODE, pair 0 | {A} again: A pair 0 twice |
| W-SET-02 | `00 00 01`. F3 to A at the time of COMMIT | Pair 0 | 50 ns earlier: MODE |
| W-SET-09 L2 | PAIRS := 2 without BEGIN. COMMIT without BEGIN. BEGIN, PAIRS := 3, BEGIN | ERR_STICKY = 2 after each, FATAL pending. PAIRS 1 and TBL_GEN 0 in the first two. After the third the transaction is open, and COMMIT gives PAIRS 3 | BEGIN, PAIRS := 2, COMMIT: ERR_STICKY 0, TBL_GEN 1 |
| W-SET-11 | Tag `00 07`, filter empty, to `ff ff ff ff ff ff`, D, then `00 00 01` and to A | VLAN, VLAN, pair 0 | No tag: pair 0 three times |
| W-SET-12 | `02 00 07 00`, `02 00 ff 0f`. Tags `10 07`, `20 07`, `40 07`, `80 07`, `e0 07`, `f0 07`, `0f ff`, `ff ff` | Pair 0 | `10 08`, `e0 08`, `00 27`, `01 07`, `08 07`, `0f fe`, `07 ff`: VLAN |
| W-SET-13 | To `01 00 5e 00 00 01`: reset state, `00 01 01`, `00 01 00` and MT(0, 33), MT(17, 0) | MODE, pair 0, pair 0, MODE | Broadcast: pair 0 four times |
| W-SET-14 | Features without CTRL_VLAN, tag `00 07` | Pair 0 | All features: VLAN |
| W-SET-18 | MT(16, 32) | BEGIN and COMMIT in one pass of at most 256 accesses | `ff ff`: no write to TBL_CTL |
| W-SET-19 | Broadcast, source, `81 00`. The same with `00 07 08` | Pair 0 twice | With `00 07 08 00`: VLAN |
| W-SET-21 | R. R with all entries 0. F3 as TCP 100 ns before COMMIT for 200 µs. Second case: 20 ms, `lose_next(TABLE)` before COMMIT and again 1 ms before the end. Third case: as the first one, with `lose_next(TABLE)` before COMMIT and again 1 µs before the end | Pair 3. From COMMIT to the end TBL_OLDEST = 1 and TBL_GEN = 2, no CC_DONE, then one with status 0. Second case: the sweeps between set nothing. The first one after the end does, and CC_DONE comes at most 15 ms after the end. Third case: no sweep before the end, then the same | 100 ns after COMMIT: pair 0, CC_DONE in the pass of COMMIT |
| W-SET-22 | `hold_old_generation(true)`, `02 00 05 00`. `set_link(false)` 500 µs later, released after 1,000 µs | No TBL_CTL write until the release. The LINK pass within it. Then BEGIN, COMMIT and CC_DONE `0x00000001` in a TABLE pass. ERR_STICKY 0 | Nothing held: BEGIN in the first CTRL pass |
| W-SET-23 | TBL_GEN `0xFFFFFFFF`. `02 00 05 00`, a broadcast frame 100 ns before COMMIT for 200 µs | TBL_GEN 0, TBL_OLDEST `0xFFFFFFFF`. CC_DONE after the end | TBL_GEN 6: 7 and 6 |
| W-SET-24 | Step 4: held by injection. Step 5: a frame of 200 µs over COMMIT. `02 00 05 00`. 20 µs later CTRL raised, 20 µs later TABLE | One pass serves each and writes only clears and WDOG_FEED. One COMMIT, one CC_DONE, after the release or the end | Nothing raised |
| W-SET-25 | Held by injection. `02 00 00 10` | CC_DONE `0x00010001` in the first CTRL pass | `02 00 05 00`: waits |
| W-SET-26 | DRIVER_OK clear. Broadcast with tag `00 07` for 200 µs. 100 µs later the link goes down. Second case: DRIVER_OK with all features instead | Pair 0. Pair 0 | The change 100 ns before the frame: LINK, VLAN |
| W-SET-27 | To D, bytes behind the address 0: lengths 0, 13, 14, 1,518, 1,519. Link down: 13 bytes, and 60 bytes to A. Link up: 64 bytes to A with tag `00 07` | `0x102`, `0x102`, 0, 0, `0x102`. `0x102`, `0x103`. `0x104` | One condition: 13 bytes, link down to D, 60 bytes to A, tag to D: `0x102`, `0x103`, `0x104`, `0x105` |
| W-LOP-04 | MT(16, 32), MT(50, 32), R. No event during the pass | Each pass ends with at most 256 accesses. No register except TIME_US and the two pending registers is read more than four times | The pass that finds the slot empty |
| W-LOP-05 | All recordings of the job `rv32`. Among them R, MT(16, 32) and MT(18, 32), each done in one pass, waiting in step 4 and in step 5, and served by a rotating run that searches all eight events | 10 · accesses + instructions ≤ 10,000 in each pass, ≤ 1,000,000 in the start sequence. The page `docs/timing.md` equals the measurement | An image with a pass of exactly 10,000 and one with a start sequence of exactly 1,000,000 |
| W-CPU-20 | HW_CAPS `0x20100100`, `0x20100105`, `0x20110104`, `0x21100104`, and with the top bit of one size set `0x20100184`, `0x20900104`, `0xA0100104` | FW_STATE := 2, no other write before it. Then only WDOG_FEED | `0x20100104`, `0x1F0F0104`: FW_STATE := 1 |

### Classifier and registers alone, L2

The test plays the CPU: BEGIN, writes to the window, COMMIT, then frames of 0 µs.

| Row | Stimulus | Expected |
| --- | --- | --- |
| W-CTL-36 | *Wide*. F3 and F6 as TCP, as UDP, protocol 1, with each type alone | `0x01`: 2 2 2 1 1 1. `0x02`: 3 1 1 1 1 1. `0x04`: 1 3 1 1 1 1. `0x08`: 1 1 1 2 2 2. `0x10`: 1 1 1 3 1 1. `0x20`: 1 1 1 1 3 1. `0x3F`: 3 3 2 3 3 2 |
| W-CTL-41 | 16 entries U(`i`), 32 entries M(`i`). D, `ff ff ff ff ff ff`, U(0), U(15), M(0), M(31), each with byte `b` changed by XOR `0x04` for `b` = 0 and `0x80` for 1 to 5 | MODE 36 times. The six addresses themselves: pair 0. Unicast list {M(0)} and multicast list {A}: M(0) and A give MODE |
| W-SET-28 | Bank with other values, BEGIN, DEFAULTS, COMMIT. BEGIN, a MAC address, DEFAULTS, COMMIT. BEGIN, `FFFFFFFF` in a word of each kind, COMMIT, `FFFFFFFF` in HOST_STATUS. `hold_old_generation(true)`, BEGIN. CC_DONE := 1 for an empty slot. CC_DONE := 2 and `0x8001` while command 1 waits. ERR_STICKY 8, `set_misuse(1)`, then ERR_STICKY := 1 | Reset values, MAC as before. The MAC address of the shadow. Reserved bits read 0, all others 1, before and after COMMIT. ERR_STICKY 2, 8, 8, 8, slot full. FATAL is pending after each change, also after the last one, which leaves 8 |

W-CTL-37, with *Wide* and types `0x3F`: pair 3 stands for the ports, 2 for the addresses,
1 for no type. `T` is F3 as TCP, `X` is F6 as TCP.

| Field | Change | Pairs |
| --- | --- | --- |
| Version | `T` byte 14 `35`, `55`, `65`, `05`, `c5`. `X` byte 14 `50`, `40`, `70`, `20`, `e0` | 1 each. `45`, `60` and `6f`: 3 |
| Header length | `T` byte 14 `44`. `4b` with total length 44 and 58 bytes, 57 bytes. `4b` with total length 48 and 62 bytes | 1. 2, 1. The ports come from bytes 58 to 61: with those of F3 there 3 |
| Total length of `T` | 19, 20, 23, 24, 275 | 1, 2, 2, 3, 3 |
| Length of the frame, `T` | 33, 34, 37, 38 bytes | 1, 2, 2, 3 |
| Flags and offset of `T` | `40 00`, `80 00`, `20 00`, `00 01`, `10 00`, `1f ff` | 3, 3, 2, 2, 2, 2 |
| Protocol of `T` | 5, 6, 7, 16, 17, 18 | 2, 3, 2, 2, 3, 2 |
| Payload length of `X` | 0, 3, 4, 40, 256 | 2, 2, 3, 3, 3 |
| Length of the frame, `X` | 53, 54, 57, 58 bytes | 1, 2, 2, 3 |
| Next header of `X` | 0, 5, 7, 16, 18, 44 | 2 each. 6 and 17: 3 |
| Type field | `T` with `86 dd`, `X` with `08 00`, `T` with `08 06`, `T` with a tag of type `88 a8` | 1 each |
| Tags | `81 00 00 05` once, twice. VLAN 5 is in the filter | 3, 1 |

### Changed rows of stage 1

| Row | From stage 2 on |
| --- | --- |
| W-RAC-12, CTRL | Exactly one CC_DONE, `0x00010001`, in the first run that reads FULL. The next run follows, reads CC_STATE = 0 and writes only the clear and WDOG_FEED |
| Sweep, TABLE | While a command waits the sweep expects *not equal* |

`NIC_STAGE` of the libraries decides which rule holds. MBOX keeps the rule of stage 1.

## What stays free

A check that rejects one of these is wrong:

- the order of the window reads, which entries behind the copy of 312 bytes are read, and bytes of a word behind the command
- the order and number of settings writes between BEGIN and COMMIT, a write of an unchanged value, and any value in a word that is no setting
- extra reads of CC_STATE, CC_SEQ, TBL_GEN, TBL_OLDEST and of the settings window
- the number of accesses within the [bounds](../handoff/stage-2-verification.md#bounds)
- a CTRL pass that finds the slot empty after an answer
- the points of stage 1, which still hold

## Defects

The *entry* is the first one at which the check must fail. The table names only what the
[detectors](detectors.md) leave open.

The trigger of a row is what the test did: a command in the slot, a COMMIT at its time, a
generation that is held. It never depends on the right answer, because a wrong one would
then look like a run without a trigger.

| ID | Test and trigger | Check, rule and entry | Neighbor |
| --- | --- | --- | --- |
| F-01 | W-CTL-03 | CHK-ACK, CTL-18: CC_DONE `0x00000001` for `0x00010001` | W-CTL-01 |
| F-02 | W-CTL-05 neighbor, MT(17, 32) | CHK-BANK, CTL-11: CC_DONE, RX_MODE 0 for `0x4` | MT(16, 32) |
| F-03 | W-CTL-17, key length 39 | CHK-BANK, CTL-01: CC_DONE with ERR, TBL_GEN + 1 | R |
| F-04 | W-CTL-16 | CHK-ACK, CTL-20: CC_DONE with ERR for OK | R with `max_tx_vq` 4 |
| F-05 | W-CTL-15 neighbor, mask 65,535 | CHK-ACK, CTL-20: CC_DONE with OK for ERR | Mask 127 |
| F-06 | W-CTL-18 | CHK-BANK, CTL-16: CC_DONE of the second VQ_PAIRS_SET, `0x018` | W-CTL-13 |
| F-07 | W-SET-21 | CHK-ACK, CCX-06: CC_DONE while a frame holds the old generation | W-CTL-14 |
| F-08 | W-CTL-08 neighbor, MT(682, 0) | CHK-BANK, CTL-13: RX_MODE `0x4` for `0xC` | MT(681, 0) |
| F-42 | W-CTL-01 | CHK-WINDOW, CCX-01: second read of `0x40010000` or `0x40010004` | W-CTL-11 |
| F-49 | W-CTL-22 without NOTF_COAL | CHK-ACK, HIF-02: CC_DONE with OK for ERR | W-CTL-25 |
| F-50 | W-CTL-06 | CHK-BANK, CTL-12: RX_MODE `0x4` for `0x8` | MT(0, 32) |
| F-51 | W-CTL-11, DEL 34 | CHK-ACK, CTL-15: CC_DONE with ERR for OK | W-CTL-39, DEL 33 |
| F-52 | W-CTL-12 | CHK-HOST, CTL-14: `config_read` with bytes 0 to 3 of A and 4 to 5 of D | W-CTL-12 neighbor, ERR |
| F-53 | W-CTL-25 | CHK-BANK, COA-04: CC_DONE of COAL_TX_SET, `0x078` of virtqueue 3 is 0 for 9 | PAIRS 4 |
| F-59 | W-CTL-08 | CHK-LOOP, LOP-04: access 257 of the pass | W-CTL-01 |
| F-79 | W-CTL-06 | CHK-REG, address map: write to `0x40001580` | MT(0, 32) |
| F-81 | W-SET-22 | CHK-REG, TBL-03: TBL_CTL := 1 while held | W-SET-22 neighbor |
| F-82 | W-SET-18 | CHK-REG, TBL-04: `pass_end` with an open transaction | `ff ff` |
| F-95 | W-CTL-31 neighbor | CHK-ACK, HIF-02: CC_DONE with OK for ERR | W-CTL-31 |
| F-96 | W-CTL-31 | CHK-BANK, CTL-13: counts 2 and 2 for 0 and 0 | W-CTL-08 neighbor |
| F-112 | W-CTL-08, MT(681, 0) | CHK-MEM: write behind the copy | W-CTL-05 |
| F-113 | W-SET-21, third case | CHK-TIME, LOP-05: first entry more than 15 ms after the end. CHK-LOOP masked | W-SET-21, first case |
| F-114 | W-CTL-38, `0x10000` | CHK-ACK, CTL-15: CC_DONE `0x00010000` for `0x00000000` | CC_SEQ 0 |
| F-115 | W-CTL-34, MT(51, 0) without its last byte | CHK-ACK, CTL-01: CC_DONE with OK for ERR | MT(51, 0) |
| F-116 | W-CTL-33, entry `0x0100` | CHK-ACK, CTL-20: CC_DONE with OK for ERR | R |
| F-117 | W-SET-24, step 5 | CHK-WINDOW, CCX-01: second read of `0x40010000` | W-SET-21 |
| F-118 | W-SET-23 | CHK-ACK, CCX-06: CC_DONE while TBL_OLDEST is `0xFFFFFFFF` | TBL_GEN 6 |
| F-119 | W-CPU-20, `0x20110104` | CHK-RESTART, start step 1: the first write other than FW_STATE := 2 | `0x20100104` |
| F-120 | W-CTL-35, `00 00 01` | CHK-BANK, CTL-01: RX_MODE `0x1` for `0xD` | W-CTL-10 |
| F-121 | W-LOP-02 L3 | CHK-LOOP, LOP-02: the clear of run 8, FATAL for HOST | W-LOP-02, only QUEUE |
| F-122 | W-LOP-05, recording `events-primary` with a request in the slot | CHK-COST, LOP-04: the MBOX pass that reads MB_STATE `0x00140001` | Recording `watchdog`, slot empty |
| M-08 | W-SET-11, promiscuous | CHK-CLASS, RXC-01: `0x105` for 0 | D with tag 7 |
| M-09 | W-SET-21 | CHK-CLASS, RXC-01: pair 0 for 3 | The same table again |
| M-27 | W-CTL-19, F1 | CHK-CLASS, RXC-01: index 50, pair 2 for 0 | F3 |
| M-28 | W-CTL-20, F4 with types `0x3F` | CHK-CLASS, RXC-01: pair 1 for 2 | F2 |
| M-40 | W-SET-02 | CHK-REG, BEH-01: access after a `classify_begin` of the same time | 50 ns earlier |
| M-43 | W-CTL-28 (a) | CHK-CLASS, RXC-01: pair 0 for 3 | F3 as TCP |
| M-44 | W-CTL-28 (c) | CHK-CLASS, RXC-01: pair 3 for 2 | F2 |
| M-52 | W-CTL-27, 4 pairs | CHK-CLASS, RXC-01: pair 0 for 2, F2 | 1 pair |
| M-56 | W-SET-19 | CHK-CLASS, RXC-01: `0x105` for 0 | 18 bytes |
| M-70 | W-CTL-41, byte 4 | CHK-CLASS, RXC-01: pair 0 for `0x104` | Byte 3 |
| M-71 | W-CTL-36, F6 as UDP, types `0x20` | CHK-CLASS, RXC-01: pair 1 for 3 | F3 as UDP |
| M-72 | W-SET-26, link | CHK-CLASS, RXC-01: `0x103` for 0 | The change before the frame |
| M-73 | W-SET-28 | CHK-REG, DEV-04: no `pending` of FATAL after the second bit | The first bit |
| M-74 | W-CTL-37, byte 14 `55` | CHK-CLASS, RXC-01: pair 3 for 1 | `45` |
| R-01 | W-CTL-16 neighbor, entry 4 | CHK-ACK, CTL-20, on clean firmware: CC_DONE with ERR where the reference expects OK | Entry 3 |

F-52 has no neighbor with a command that gets OK: its two COMMITs raise TBL_GEN by 2, and
CHK-BANK finds that for every address.

F-05 and F-01 commit before they answer. CHK-ACK judges CC_DONE first, and CHK-BANK is
silent at an entry that CHK-ACK has rejected.

F-113 needs the mask for the same reason as F-105: a level that differs from the right
expectation obliges the sweep, and CHK-LOOP knows it at the end of that pass. The second case does not show it: a
sweep that sees the old generation has TABLE served, and that service becomes the value
to compare with.

## Limits of these rows

| Not shown | Where |
| --- | --- |
| A slot that changes while a command waits (CCX-03) | Needs an abort of the control queue, stage 3 |
| Restart inside a command | Stage 4. The rows of stage 1 restart outside of one |
| `P` of 1 and 3 | No profile has it. The bounded check of the validator covers 1 to 4 |
| Every single value of a field | The bounded check of the validator |
| Copy of a list of 17 to 49 entries with a second list | The random host. The rows have 16, 17, 50, 51 and 52 |
