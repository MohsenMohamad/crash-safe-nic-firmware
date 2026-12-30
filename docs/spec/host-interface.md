# Host interface

The device is a virtio 1.x network device with split rings. Layouts and command
numbers come from virtio 1.3 and `linux/virtio_net.h`. This file fixes the
subset, the choices virtio leaves open, and the vhost-user mapping.

Basis marks: `V` a virtio rule, `D` a design decision, `L` a constraint observed
in Linux 6.8 or QEMU 10.2. Sources are in [references](references.md).

## Offered features

| Bit | Name | Commands that need it |
| ---: | --- | --- |
| 5 | MAC | |
| 16 | STATUS | |
| 17 | CTRL_VQ | All |
| 18 | CTRL_RX | PROMISC, ALLMULTI, MAC_TABLE_SET |
| 19 | CTRL_VLAN | VLAN_ADD, VLAN_DEL |
| 22 | MQ | VQ_PAIRS_SET |
| 23 | CTRL_MAC_ADDR | MAC_ADDR_SET |
| 32 | VERSION_1 | |
| 53 | NOTF_COAL | COAL_TX_SET, COAL_RX_SET |
| 60 | RSS | RSS_CONFIG |

- **HIF-01** (D) The device offers exactly these features.
- **HIF-02** (D) A command whose feature is not in FEAT_DRIVER returns ERR and changes nothing.
- **HIF-03** (D) A driver that leaves out any of VERSION_1, CTRL_VQ and MQ is unsupported: the firmware starts no queue and reports a FEATURES event.

HIF-03 exists because virtio moves the control queue to index 2 when neither MQ
nor RSS is negotiated. Refusing this legal choice does not conform to virtio,
which wants an unsupported feature set rejected during negotiation. The
vhost-user path cannot do that. Linux 6.8 negotiates all offered features (L).

## Configuration space

24 bytes, little-endian.

| Offset | Field | Value |
| ---: | --- | --- |
| 0 | `mac[6]` | MAC address of the active settings bank |
| 6 | `status` u16 | Bit 0 link up |
| 8 | `max_virtqueue_pairs` u16 | `P` |
| 10 | `mtu` u16 | 0. Feature not offered |
| 12, 16 | `speed` u32, `duplex` u8 | `0xFFFFFFFF`, `0xFF`. Feature not offered |
| 17 | `rss_max_key_size` u8 | 40 |
| 18 | `rss_max_indirection_table_length` u16 | 128 |
| 20 | `supported_hash_types` u32 | `0x3F`: IPv4, TCPv4, UDPv4, IPv6, TCPv6, UDPv6 |

- **HIF-04** (D) A change of the shown link state updates `status` first and then sends one configuration change notification. While DRIVER_OK is clear it only updates `status`. If it did so after the last RESET_REQ was raised, one notification is sent when DRIVER_OK rises, however often `status` has changed.

The last sentence is needed on the QEMU path. Linux reads `status` right after its
own DRIVER_OK (L), but DRIVER_OK of the device rises only after the reset, up to
40 ms later (VHU-06). A change in between would stay unnoticed until the next one.
Every change counts, also one that is taken back: Linux may have read the value in
between. A change before the first RESET_REQ after power-on needs no notification,
because no driver has read `status` yet. The device sends the notification by itself,
at the moment at which DRIVER_OK rises.

Known limit: QEMU changes the configuration generation only with such a
notification. A MAC_ADDR_SET changes `mac` without one, because the driver
itself asked for the change.

## Rings

- **RNG-01** (V) Ring indices are 16-bit and wrap. The pending count is `(u16)(avail_idx - next_fetch)`.
- **RNG-02** (V) The used element is written before the used index.
- **RNG-03** (V) When a notification is due by the [coalescing rules](#notification-coalescing), the device reads `avail.flags` after the used index is visible. It notifies if bit 0 is clear. If the bit is set it does not, and the chains count as reported (D).
- **RNG-04** (D) The used length equals the number of bytes written to the chain.
- **RNG-05** (V) An RX header has `flags` 0, `gso_type` 0 and `num_buffers` 1. Its other fields are 0 (D).
- **RNG-06** (D) `used.flags` stays 0, so the driver always kicks.

The device treats ring contents as untrusted and validates a chain before it
counts as fetched. Any row below moves the queue to ERROR. The used ring does
not advance for the bad chain, and later chains are not fetched. Chains that were
fetched before it are finished and returned.

| ID | Bad ring content | Cause code |
| --- | --- | ---: |
| RNG-10 | Pending count larger than the ring | 1 |
| RNG-11 | Head or `next` index outside the ring | 2 |
| RNG-12 | Chain longer than the ring size, including loops | 3 |
| RNG-13 | Buffer range that overflows 64 bits or is not inside one guest memory region | 4 |
| RNG-14 | INDIRECT flag set | 5 |
| RNG-15 | Device-readable descriptor after a device-writable one | 6 |
| RNG-16 | TX chain with fewer than 12 readable bytes, RX chain without a writable byte, or control chain with fewer than 2 readable bytes or without a writable byte | 7 |

The device checks RNG-10, then the head, then each descriptor in chain order.
The first bad descriptor decides, with its lowest cause code. RNG-16 is checked
last. With NEXT set, a bad `next` is a fault of the descriptor that holds it: with a bad
buffer in the same descriptor the cause is 2. RNG-12 is a fault of the descriptor after
the last allowed one, so a fault in that last one decides before it.

A zero-length descriptor is legal, its address is not checked, and it
counts toward the chain limit (D). Validation happens at each fetch, so an RX
ring is checked only when a frame selects it.

## Control commands

Every command is `class, command, data`. The device writes one status byte: OK 0
or ERR 1, to the first writable byte. The driver may split the bytes over
descriptors in any way.

- **CTL-01** (D) A command that returns ERR changes no setting.
- **CTL-02** (D) A command that returns OK governs every packet whose classification starts after the status byte is visible to the host.
- **CTL-03** (D) No packet is classified with a mixture of old and new settings.
- **CTL-04** (D) Two executions of a command in a row leave the same settings and return the same status as one.

| Class/cmd | Name | Data | OK when |
| --- | --- | --- | --- |
| 0/0, 0/1 | PROMISC, ALLMULTI | u8 | Length 1, value 0 or 1 |
| 1/0 | MAC_TABLE_SET | u32 `nu`, `nu`×6, u32 `nm`, `nm`×6 | Length is exactly 8 + 6(`nu`+`nm`). See CTL-13 for longer commands |
| 1/1 | MAC_ADDR_SET | 6 bytes | Length 6, first byte bit 0 clear |
| 2/0, 2/1 | VLAN_ADD, VLAN_DEL | u16 | Length 2, value ≤ 4095 |
| 4/0 | VQ_PAIRS_SET | u16 | Length 2, 1 ≤ value ≤ `P` |
| 4/1 | RSS_CONFIG | [Below](#rss_config) | [Below](#rss_config) |
| 6/0, 6/1 | COAL_TX_SET, COAL_RX_SET | u32 `max_packets`, u32 `max_usecs` | Length 8 |

Everything else returns ERR.

- **CTL-10** (V) MAC_TABLE_SET replaces both lists. It also replaces both overflow modes (D).
- **CTL-11** (D) If `nu` exceeds the unicast table, the command returns OK, the unicast list becomes empty and unicast overflow mode turns on.
- **CTL-12** (D) If `nm` exceeds the multicast table, the same applies to the multicast list and mode.
- **CTL-13** (D) A MAC_TABLE_SET longer than the command window returns OK if CTRL_RX was negotiated, empties both lists and turns on both overflow modes. Any other command longer than the window returns ERR.
- **CTL-14** (V) MAC_ADDR_SET updates the configuration space `mac` before the status byte is visible.
- **CTL-15** (D) Adding a present VLAN or deleting an absent one returns OK.
- **CTL-16** (V) VQ_PAIRS_SET turns RSS off.
- **CTL-17** (V) Once the status byte of VQ_PAIRS_SET is visible, no frame enters an RX queue pair at or above the new count until a later command allows it.
- **CTL-18** (D) Arithmetic on host-supplied counts cannot wrap.

The filter lists are stored in the order of the command, duplicates included. An
entry may be any address, also zero or one of the other kind.

Overflow returns OK because Linux only logs ERR and would then lose traffic (L).

### RSS_CONFIG

| Offset | Field | Valid when |
| ---: | --- | --- |
| 0 | `hash_types` u32 | Subset of `0x3F`. Bits 0 to 5: IPv4, TCPv4, UDPv4, IPv6, TCPv6, UDPv6 |
| 4 | `indirection_table_mask` u16 | `T` − 1, where `T` is a power of two from 1 to 128 |
| 6 | `unclassified_queue` u16 | Less than `P` |
| 8 | `table[T]` u16 each | Every entry less than `P` |
| 8+2`T` | `max_tx_vq` u16 | 1 to `P`. Otherwise unused |
| 10+2`T` | `key_length` u8 | 40 |
| 11+2`T` | `key` | Exactly 40 bytes, then the end |

- **CTL-20** (V) RSS_CONFIG replaces the table, key, hash types and unclassified queue together, and turns RSS on. It leaves the pair count unchanged (D).
- **CTL-21** (V) Table entries are RX queue pair numbers. Entry 3 selects virtqueue 6.
- **CTL-22** (V) The queue pair is `table[hash & mask]` with the Toeplitz hash. A frame without an enabled hash type uses `unclassified_queue`.
- **CTL-23** (V) Hash type precedence is TCP, UDP, then IP. The hash uses the first enabled type that the frame has.
- **CTL-24** (D) Parsing looks past one 802.1Q tag and past IPv4 options. A fragment, a packet too short for its ports, or an IPv6 packet with extension headers has only its IP type.

Table entries are not checked against `max_tx_vq`, because Linux 6.8 can send an
older value there after `ethtool -L` (L). A key length other than 40 is refused
(D).

The *Microsoft example key*, 40 bytes:

```text
6d 5a 56 da 25 5b 0e c2 41 67 25 3d 43 a3 8f b0 d0 ca 2b cb
ae 7b 30 b4 77 cb 2d a3 80 30 f2 0c 6a 42 b7 3b be ac 01 fa
```

Hash check: with this key and source 66.9.149.187:2794, destination
161.142.100.80:1766, the TCPv4 hash is `0x51ccc178` and the IPv4 hash is
`0x323e8fc2`. With `T` = 128 the TCP table index is 120.

### Worked example

One unicast and two multicast addresses, 28 bytes including class and command:

```text
01 00  01 00 00 00  02 11 22 33 44 55
       02 00 00 00  33 33 00 00 00 01  01 00 5e 00 00 01
```

With the first count changed to `56 55 55 55`, 6 × count wraps to 4 in 32-bit
arithmetic. The command must return ERR.

## Receive classification

Steps run in order. The first rejection decides.

1. Broadcast is accepted.
2. Promiscuous mode accepts everything and skips step 5.
3. Unicast is accepted if it equals the MAC address or a unicast entry, or in unicast overflow mode.
4. Multicast is accepted if it equals a multicast entry, or in all-multicast or multicast overflow mode.
5. If CTRL_VLAN was negotiated and the frame carries an 802.1Q tag (type `0x8100`), its identifier, the low 12 bits of the two bytes behind the type, must be in the filter. Untagged frames pass. A frame shorter than 18 bytes counts as untagged.
6. With RSS on, the queue pair comes from RSS. With RSS off and `n` pairs it is `H mod n`, where `H` is the Toeplitz hash with the Microsoft example key and all six hash types enabled. A frame without a hash type goes to pair 0.

- **RXC-01** (D) Classification follows exactly these steps.
- **RXC-02** (D) A frame uses the settings generation that is active when its classification starts. The link state and FEAT_DRIVER count at the same moment.

A frame has these hash types. The [length and link](behavior.md#packet-accounting)
tests come before, so it has 14 to 1,518 bytes here.

| Type | The frame has it if |
| --- | --- |
| IPv4 | The type field is `0x0800`. At least 20 bytes follow, the version is 4, the header length is 20 or more, the total length is not below it, and the frame holds the complete header |
| IPv6 | The type field is `0x86DD`. At least 40 bytes follow, and the version is 6 |
| TCP, UDP | It has an IP type, the protocol field is 6 or 17, it is no fragment, and the packet holds the 4 bytes of the ports |

The type field is the one behind the tag if there is a tag. A second tag is not
looked past, so such a frame has no type. For IPv6 the protocol field is `next
header` of the fixed header. A packet ends at the end of the frame or where its
length field says, whichever is first. A fragment has the more-fragments bit or an
offset other than 0. Checksums are not examined.

The hash input is source address, destination address, source port and destination
port, as they stand in the packet. An IP type uses the addresses only.

Virtio requires steering by flow when several pairs are enabled without RSS, and
leaves the method open (V). It recommends that a flow follows its last transmit
queue. That is left out (D).

## Notification coalescing

- **COA-01** (D) If either value is 0, the device notifies for every used chain, subject to RNG-03.
- **COA-02** (D) Otherwise it notifies at `max_packets` used chains, or `max_usecs` after the first unreported one, whichever is first.
- **COA-03** (V) A new setting applies immediately to chains already waiting.
- **COA-04** (V) COAL_TX_SET affects every TX queue and COAL_RX_SET every RX queue.
- **COA-05** (D) A queue that reaches HALTED sends its waiting notification, unless a device reset is requested.

The control queue is never coalesced. Virtio treats coalescing as best effort.
The exact rules here are stricter so that they can be tested. COA-01 and COA-02
apply in RUN and ERROR. In STOPPING and ABORTING only COA-05 notifies.

A chain is *used* when its used index is visible. Each RX and TX queue keeps the number of
its unreported chains and the time at which the first of them was used.

| Moment | In RUN and ERROR | In STOPPING and ABORTING |
| --- | --- | --- |
| A chain is used | The number rises by 1. With a value of 0, or at `max_packets` or more, a notification is due | The number rises by 1 |
| The time of the first unreported chain + `max_usecs` | Due, if a chain is unreported and no value is 0 | Nothing |
| COMMIT | Due at once if the new values say so for what is waiting, also if the new time has passed | Nothing |
| The queue becomes HALTED | | Due, if a chain is unreported and no reset is requested |

The values are those of the active bank at that moment. When a notification is due, RNG-03
decides whether it is sent. The number is 0 afterwards in both cases, and the timer does not
run. RESUME and START begin with 0. The time is a 64-bit sum in nanoseconds, so
`max_usecs` = `0xFFFFFFFF` is 4,294.967295 s and does not wrap. If a chain is used at the time at
which the timer is due, the chain counts first, and one notification covers it too.

Virtio counts packets, lets the device notify more or less often, and says that a device
sends nothing as long as notifications are suppressed (V). Counting a chain when it is
used, and not making up for a withheld notification later, are choices (D). Linux looks
at the used ring again after it has allowed notifications (L).

Between RESET_REQ and ABORT a queue is still in RUN, so it notifies by COA-01 and COA-02.
Nothing does after RESET_DONE (RST-02).

## Reset

| Setting after reset | Value | Basis |
| --- | --- | --- |
| MAC filters, overflow modes | Empty, off | V |
| VLAN filter | Empty | V |
| Queue pairs, RSS | 1, off | V |
| Coalescing | 0, 0 for every queue | V |
| Promiscuous, all-multicast | Off, off | D |
| MAC address, link, counters, policy | Unchanged | D |

*Complete* means that RESET_DONE is accepted.

- **RST-01** (V) A reset is reported complete only when no queue has DMA in flight.
- **RST-02** (V) After completion the device neither accesses rings nor notifies until DRIVER_OK.
- **RST-03** (V) Host settings equal the table above when the reset completes.
- **RST-04** (D) A control command still pending when the control queue is aborted is discarded without completing. No command completes after RESET_DONE until DRIVER_OK. A reset during MAC_ADDR_SET may leave the old or the new address.
- **RST-05** (D) A reset completes within 40 ms of the request, even if DMA never finishes.

At power-on the device has the reset values and the factory MAC address
`02:4e:49:43:00:01`. The MAC address survives a reset because the driver reads
it before this device sees the reset, and would otherwise expect a different
address (L).

Virtio does not define promiscuous mode after reset. QEMU's own device starts
with it on. Off is chosen so that a missing filter update shows as lost traffic.

## Vhost-user mapping

The Linux guest runs in QEMU 10.2.0 or later with
`vhost-user-test-device-pci,chardev=…,virtio-id=1,num_vqs=9,vq_size=256,config_size=24`
and guest memory from a shared memory backend.

| ID | Rule (L unless marked) |
| --- | --- |
| VHU-01 | The adapter negotiates protocol features MQ, REPLY_ACK, BACKEND_REQ and CONFIG only. |
| VHU-02 | It answers feature and configuration reads only after the first FW_STATE other than 0. |
| VHU-03 (D) | A queue is host-enabled from the first moment that it has both a kick descriptor and enable 1, until SET_VRING_ENABLE 0 or GET_VRING_BASE. |
| VHU-04 | The reply to GET_VRING_BASE is sent when the queue is HALTED or DISABLED. It carries the next index to fetch. If the queue has not entered RUN since its last SET_VRING_BASE, it carries that base. |
| VHU-05 (D) | At SET_VRING_BASE of the control queue with base 0, the adapter requests a device reset. With another base it resumes with settings unchanged. |
| VHU-06 (D) | It raises DRIVER_OK when all 2`P`+1 queues are host-enabled and no reset is requested. A driver without MQ never reaches this state, so it gets no service and no event on this path. |
| VHU-07 (V) | The device reads the available index with acquire order, before any ring entry or descriptor that it covers. It writes the used index with release order, after the used element. A full barrier separates the write of the used index from the read of `avail.flags`. |
| VHU-08 (D) | When the vhost-user connection closes, the adapter clears host-enable of every queue. If a queue has entered RUN during this connection, it also requests a device reset. It keeps the guest memory mapped until RESET_DONE is accepted, then unmaps it and accepts the next connection. If no queue has entered RUN, it unmaps and accepts at once. |
| VHU-09 (L) | When a queue that is host-enabled gets a new call descriptor, the adapter signals this descriptor once. |
| VHU-10 (L) | A new memory table applies to every chain that is fetched after it. The old mapping stays until the last chain that was fetched with it has ended. |
| VHU-11 (L) | While no queue is host-enabled, the adapter sends no message of its own. A configuration change notification that is due in this time is sent when a queue is host-enabled again, once. |

VHU-09 covers a window in QEMU 10.2. It enables all rings while they still have a call
descriptor that nobody listens to, and hands over the real ones afterwards. A
notification in between would be lost, and Linux waits for its first command without a
time limit. A driver must accept a notification without a cause (V).

VHU-10 and VHU-11 follow from the vhost-user protocol. A front-end may change the memory
table while rings run. A device whose rings are all stopped is suspended, and it must not
send messages then.

VHU-07 is needed because the guest and the device are separate processes that
share memory. Without the full barrier even an x86 processor may read
`avail.flags` before the used index is visible, and a notification is lost. Each
of the three orders is one named function in `adapter/`. Ring indices and flags
in guest memory are accessed through these functions only. RNG-06 makes a
barrier before reading the available index unnecessary, because the driver
always kicks.

VHU-08 covers a QEMU process that ends without a ring stop. The mapping stays
valid until the adapter removes it, so DMA in flight is harmless until the reset
completes within the bound of RST-05.

DRIVER_OK stays set over a ring stop, so after a pause each queue resumes as
soon as it is host-enabled. RESUME with the kept indices is right there: the
device does not offer VIRTIO_F_RING_RESET, so a driver cannot reset a single
queue, and QEMU hands back the index of VHU-04. A new base counts only at START.

In a start sequence of QEMU 10.2 the control queue comes last, and every enable
follows all base and kick messages (L). VHU-03 treats a started but disabled
ring as stopped. The protocol would process and discard its TX chains; this
device sends enable 0 only directly before a stop.

VHU-05 exists because this QEMU device reports neither reset nor DRIVER_OK to
the backend. A paused and resumed guest produces the same messages as a driver
reload, but keeps the control queue index. The rule misreads a pause that
follows an exact non-zero multiple of 65,536 control commands as a reset. This
limit is documented for users.

This QEMU device has one interrupt vector, so Linux checks every queue at each
interrupt. Guest tests can therefore hide a lost notification. RNG-03 and the
COA rules are shown with the random host only.

DEVICE_NEEDS_RESET cannot reach the guest on this path, and Linux 6.8 does not
react to it. The device never sets it.
