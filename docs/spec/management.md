# Management and retained state

## Mailbox

One client uses one request slot and one reply slot. The device model exposes
them on a local UNIX socket and accepts one connection. A message is 20 to 256
bytes, little-endian. The device model closes the connection on any other size
and on power loss. A closed connection does not empty the request slot. The
reply of a lost client is published and dropped.

| Offset | Field | Size | Request | Reply |
| ---: | --- | ---: | --- | --- |
| 0 | `version` | 1 | 1 | 1 |
| 1 | `opcode` | 1 | Command | Same |
| 2 | `flags` | 2 | 0 | Bit 0 reply, bit 1 retry allowed |
| 4 | `seq` | 4 | Request number. 0 in HELLO | Same |
| 8 | `length` | 2 | Payload bytes, 0–236 | Same rule |
| 10 | `status` | 2 | 0 | Result code |
| 12 | `boot_id` | 4 | 0 | Current BOOT_COUNT |
| 16 | `crc` | 4 | CRC-32 (IEEE 802.3, as zlib) of header and payload, with this field 0 | Same rule |
| 20 | payload | `length` | | |

Checks run in this order. The first failure gives the status.

| # | Check | Status | Code |
| ---: | --- | --- | ---: |
| 1 | Received bytes in MB_STATE = 20 + `length`, and `length` ≤ 236 | E_LEN | 1 |
| 2 | `crc` matches | E_CRC | 2 |
| 3 | `version` is 1, and `flags`, `status` and `boot_id` are 0 | E_PROTO | 3 |
| 4 | `opcode` is known | E_OPCODE | 4 |
| 5 | HELLO only: `seq` is 0, `length` is 0. Then HELLO is answered and skips the rest | E_ARG | 7 |
| 6 | `seq` is last + 1, or repeats the last `seq` with the same `crc` while a reply is stored | E_SEQ | 5 |
| 7 | Command is allowed now | E_STATE, E_BUSY | 6, 8 |
| 8 | Payload length and arguments are valid | E_ARG | 7 |

The retry flag is set only for E_CRC and E_BUSY. The core commands never return
E_STATE or E_BUSY. The [update extension](update.md) uses them, and codes 9 and
10.

- **MBX-01** A request that repeats the last `seq` and `crc` returns the stored status and payload with the current `boot_id`. It is not executed again.
- **MBX-02** A request rejected by checks 1 to 6, HELLO and E_BUSY leave the last `seq` and the stored reply unchanged.
- **MBX-03** Any other request consumes its `seq`, whatever its status.
- **MBX-04** A policy change, its `seq` and its reply are saved in one retained record commit.
- **MBX-05** The reply is published after that commit.
- **MBX-06** A request is answered within 20 ms of virtual time. This is six times the LOP-02 bound.
- **MBX-07** RESTART commits its reply, publishes it and then restarts the CPU.

`seq` starts at 1 and wraps from 2^32 − 1 to 0. HELLO returns the last `seq`, or
0 after a lost record. After a new `boot_id`, a lost reply or a new connection
the client sends HELLO. If the last `seq` is that of its unanswered request or
the one before, it repeats the request unchanged. Otherwise the record was lost,
and it continues with last + 1.

### Commands

| Code | Command | Request payload | Reply payload |
| --- | --- | --- | --- |
| `0x01` | HELLO | None | u32 last `seq`, u32 its `crc`, u32 firmware version, u32 HW_CAPS |
| `0x10` | QOS_SET | `P` entries of 16 bytes: u32 m, u32 x, u8 w, 7 bytes 0 | None |
| `0x11` | QOS_GET | None | Policy in the same form, then `P` × u32 Q_RATE |
| `0x20` | STATS_GET | u32 group | Group 0: the 16 device counters. Group 1: Q_BYTES of each virtqueue |
| `0x21` | HEALTH_GET | None | u32 FW_STATE, u32 START_CAUSE, u32 EVT_HEAD, 8 × u32 fault counters |
| `0x22` | QUEUE_GET | u32 queue | u32 each: Q_STATE, Q_HOST, Q_INFLIGHT, Q_ERR, Q_RATE, Q_BYTES, wanted state (0 stopped, 1 RUN), under recovery (0, 1) |
| `0x23` | LOG_READ | u32 kind, u32 offset | Up to 128 raw bytes from the offset, empty past the end. The offset must be a multiple of 4. Kind 0: trace header and trace. 1: panic record. 2: event ring |
| `0x40` | RESTART | None | None |

HELLO request, 20 bytes:

```text
01 01 00 00  00 00 00 00  00 00 00 00  00 00 00 00  93 20 50 bd
```

QOS_SET request for the policy of the [bandwidth
examples](qos.md#worked-examples) with `x` = 10,000,000 for queues 0 to 2, `seq`
1. Header, then queue 0 to 3:

```text
01 10 00 00  01 00 00 00  40 00 00 00  00 00 00 00  ac a3 40 3c
80 84 1e 00  80 96 98 00  01 00 00 00  00 00 00 00
00 00 00 00  80 96 98 00  01 00 00 00  00 00 00 00
00 00 00 00  80 96 98 00  02 00 00 00  00 00 00 00
00 00 00 00  40 42 0f 00  01 00 00 00  00 00 00 00
```

### Asynchronous events

A ring of 32 entries: u32 number, u32 TIME_US, u16 type, u16 queue (`0xFFFF` if
none), u32 argument. The entry is written before EVT_HEAD.

| Type | Event | Argument | Fault counter |
| ---: | --- | --- | ---: |
| 1 | START | START_CAUSE | |
| 2 | CONFIG_LOST | 0 | 0 |
| 3 | FEATURES: driver unsupported | Low word of FEAT_DRIVER | 1 |
| 4 | QUEUE_ERROR | Q_ERR | 2 |
| 5 | DMA_STUCK | Q_AGE_US | 3 |
| 6 | LOST_EVENT | Event bit | 4 |
| 7 | MISUSE | ERR_STICKY | 5 |
| 8 | ABNORMAL_START | START_CAUSE | 6 |
| 9 | FAILED | 0 | 7 |

Example: event 3, QUEUE_ERROR on queue 0 with cause 2, at 25,000 µs:

```text
03 00 00 00  a8 61 00 00  04 00 00 00  02 00 00 00
```

- **EVT-01** Event numbers equal EVT_HEAD before the write. They continue across a CPU restart. A gap tells the client that it lost events.
- **EVT-02** The firmware never waits for the client.

## Retained RAM layout

| Offset | Content |
| ---: | --- |
| `0x0000` | Retained record, slot A, 1 KiB |
| `0x0400` | Retained record, slot B, 1 KiB |
| `0x0800` | Panic record, 24 bytes |
| `0x0FF8` | Trace header: magic `0x54524143`, count of records written |
| `0x1000` | Trace, 256 × 8 bytes |

A trace header with a wrong magic is replaced by an empty trace at start: first
the count 0, then the magic. The panic magic is cleared at a power-on start.

## Retained record

| Offset | Field |
| ---: | --- |
| 0 | `valid` u32, `0x5245434F` when valid |
| 4 | `generation` u32 |
| 8 | `length` u16 = 372, `version` u16 = 1 |
| 12 | `crc` u32 over bytes 4 to 11 and the body |
| 16 | Policy: 4 × {u32 m, u32 x, u32 w} |
| 64 | Last `seq`, last request `crc`, u32 each |
| 72 | Stored reply, 256 bytes |
| 328 | Fault counters, 8 × u32 |
| 360 | TIME_S of the last three abnormal starts, 3 × u32, newest first |
| 372 | Number of abnormal starts, u32 |
| 376 | Failed flag, u32 0 or 1 |
| 380 | Reserved, 8 bytes 0. End at 388 |

A profile with fewer than four TX queues stores defaults in the unused entries.

Commit, one 32-bit write at a time:

1. Write 0 to `valid` of the *target* slot: the invalid one, or the older one.
2. Write bytes 4 to 11 and the body, then `crc`.
3. Write `valid`.

- **RET-01** At start the firmware loads the valid slot with the newer generation: `(i32)(genA - genB) > 0`.
- **RET-02** A CPU restart at any instruction of a commit leaves the previous or the new record loadable.
- **RET-03** A record with a wrong `valid`, `version`, `length` or `crc` is not loaded.
- **RET-04** Fault counters are committed with the next request or sweep. A CPU restart may lose the counts of the last 10 ms. The ABNORMAL_START count is committed during the start sequence.
