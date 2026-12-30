# Behavior

The firmware can be stopped at any point and started again while traffic runs.
Every operation reads durable state, makes one atomic commit and only then
acknowledges. An operation repeated before its acknowledgement changes nothing.

The firmware controls a network adapter: feature negotiation, filters, queues,
transmit bandwidth, health and management. The adapter hardware is a software
model. It moves every packet. The firmware never reads or writes packet bytes.

## Commit rule

| Operation | Durable input | Commit | Acknowledgement |
| --- | --- | --- | --- |
| Host control command | Command slot | Settings bank swap | CC_DONE |
| Policy change | Mailbox request slot | Retained record made valid | MB_DONE |
| Host reset | RESET_REQ and queue states | Settings bank swap to reset values | RESET_DONE |
| Queue start, stop, recovery | Queue states and host enables | Each queue command | None. The state is the answer |
| Rate update | Policy and byte counters | None. Every prefix of the writes is safe | None |

- **SYS-01** An acknowledged operation is committed.
- **SYS-02** Repeating an operation from its start, after a CPU restart at any point before its acknowledgement, gives the same final state and the same status as one uninterrupted execution.

*State* here means settings, policy, queue states, status and replies. Counters
and ring positions of frames in flight may differ. The one exception is
IMG_ACTIVATE of the [update extension](update.md#session).

## Parts and roles

| Part | Language | Role |
| --- | --- | --- |
| Firmware | C23, freestanding, no heap | The product under test. Runs on the adapter's 32-bit CPU |
| Device model | C++23 | Registers, queues, DMA, classifier, rate limiters, timers, fault injection |
| Vhost adapter | C++23 | Connects the device model to QEMU, so a stock Linux driver can use the device |
| Random host | C++23 | In-process host that sends legal and illegal requests and checks every result |
| Test package | Python 3.14 | Guest control, management client, campaigns, reports |

The device model, the vhost adapter and the native firmware run in one thread.

The same firmware source has two builds. The *native build* links into the
device model. The *RV32 build* is a 32-bit RISC-V binary that a CPU emulator
executes inside the device model.

## Terms

| Term | Meaning |
| --- | --- |
| Host | Whatever drives the device: the Linux guest or the random host |
| Virtio, vhost-user | Virtio is the standard interface between a driver and a virtual device. Vhost-user is a socket protocol through which QEMU, the machine emulator, hands a virtio device to another process |
| Virtqueue, ring | A queue in guest memory. The driver offers buffers in its *available ring*. The device returns them in its *used ring* |
| Descriptor, chain | A descriptor is an address, a length and flags. Linked descriptors form a chain, which is one buffer |
| Doorbell | The driver's signal that new chains are available. Vhost-user calls it *kick* |
| DRIVER_OK | The driver has finished its setup |
| RSS | Receive queue selection by a hash of addresses and ports. The hash function is called Toeplitz |
| Coalescing | One notification for several used chains |
| Settings bank | One complete set of host settings in the device. Two exist, one is active |
| Level | The current value of a hardware condition, as opposed to the event that it changed |
| ABORT, FORCE | Queue commands that give up unfinished work. See the [queue states](device-interface.md#queue-states) |
| Reconciler | Code that compares wanted with actual state and takes one step towards it |
| Witness | One exact scenario with its expected result |
| Planted defect | A deliberate fault that a named check must find |
| Host settings | RX mode, MAC address and filters, VLAN filter, queue pairs, RSS and coalescing |
| Policy | Bandwidth configuration, set through the management mailbox |
| Pass | One iteration of the firmware loop, running at most one handler |
| Quiescent | No command pending, no queue stopping or aborting, no settings transaction open, no packet in classification or delivery |
| Generation | Number of the active settings bank. Every received packet uses exactly one |
| CPU restart | Only the firmware CPU restarts. Registers, queues, settings and retained RAM keep their contents, with the exceptions listed in the [device interface](device-interface.md#global-registers) |
| Power loss | Everything is lost except flash |
| Retained RAM, retained record | Device memory that survives a CPU restart, and the checked copy of policy and last reply in it |
| Virtual time | Simulated time. Under the *test clock* it advances only under test control, under the *guest clock* by BEH-05 |
| Sweep | Periodic re-evaluation of every level, independent of events |

## Parameters

Tests run in two profiles. The small profile makes exhaustive exploration
possible. It is unusable with the Linux driver, which needs larger rings.

| Parameter | Primary | Small | Basis |
| --- | ---: | ---: | --- |
| Queue pairs `P` | 4 | 2 | Initial choice. Enough for contention and holes |
| Virtqueues `2P+1` | 9 | 5 | Virtio layout, control queue last |
| Ring entries | 256 | 8 | Linux 6.8 stops a transmit queue below about 19 free entries. RSS_CONFIG arrives in up to 6 descriptors |
| Unicast / multicast filter entries | 16 / 32 | 2 / 2 | Initial choice |
| RSS table entries / key bytes | 128 / 40 | 128 / 40 | Linux 6.8 uses fixed arrays of this size |
| Link rate `C` | 10,000,000 kbit/s | 1,000,000 kbit/s | Initial choice. Rates below 1,000,000 are unsupported |
| Frame length on the wire | 14–1,518 bytes | same | Linux 6.8 posts 1,530-byte buffers, 12 of them header |
| Control command window | 4,096 bytes | same | Largest command without overflow is 309 bytes. 4,096 bytes hold up to 681 MAC addresses |
| DMA latency | 1–200 µs, seeded | 1–4 µs | Test stimulus, not a hardware claim |
| Classification of a frame | 0–200 µs, seeded | 0–4 µs | The same |

Frame length counts bytes from the destination MAC to the end of the payload.
The frame check sequence is outside this contract.

## Time and order

- **BEH-01** Events with the same virtual timestamp are applied in this order: host writes, completions, timer expiry, watchdog expiry, firmware pass, packet arrival. *Completions* are ends of DMA operations, ends of classification and frames that have left the wire. *Timers* are the one of the firmware, those of the coalescing, and the limiter.
- **BEH-02** Under the test clock, a given build, profile and replay file produce the same register trace on every run.
- **BEH-05** Under the guest clock, virtual time follows the monotonic clock of the machine that runs the device model. It advances in steps of at most 1 ms and never goes back. Within a step, events and firmware passes happen at their own virtual times and in the order of BEH-01, as under the test clock. A lag above 100 ms is cut to 100 ms, and the cut time is recorded.

The guest clock is used only when a real guest is connected. All other tests use
the test clock. If firmware accesses bring virtual time ahead of the monotonic
clock, it waits for that clock. Host writes are applied between two steps, so none waits
longer than one step, even after the process was delayed. Of a lag the cut leaves 100 ms.
In this time the sweeps run and the firmware feeds its watchdog.

Each firmware device access takes 100 ns of virtual time. It takes effect at its
start. Computation and a CPU restart take none, so both builds see the same time.
[Computing time](firmware.md#computing-time) is limited on its own.
A CPU start takes effect at the moment of the restart, and the watchdog and the
bound of STA-02 count from there. An access that has taken effect keeps its 100 ns
even if the CPU restarts at it or during them. The new start makes its first access
when they are over. If the restart comes before the access, the access does not
happen and takes no time.
While the CPU waits, time moves to the next event. In the RV32 build, 1,000,000
instructions without a device access count as an expired watchdog. Between two
device accesses the test scheduler may apply any other event. BEH-01 orders only
events that fall due by themselves. A packet that arrives at the time of an access
therefore comes after that access, and packets of one time arrive in the order in
which they were sent. An event that another one makes due at the same time comes
next if its place in the order has passed. So a classification that takes no time
ends before the next packet arrives. If the scheduler ends a DMA operation just before an
access, everything that this makes due at the same time comes before the access too. The
wire chooses its next frame, and a queue looks for its next chain, when all completions of
the same time are applied. A CPU restart may be injected at any device access, and in the
RV32 build also between any two instructions. The test chooses its start cause. The
default is 2.

Every deadline in this specification assumes that no CPU restart happens inside
it. After a restart the deadline starts again.

## Ownership

Each fact has one owner. The owner's copy decides after a restart.

| State | Owner | After a CPU restart |
| --- | --- | --- |
| Host settings, negotiated features | Device model bank and registers | Unchanged |
| Queue state, ring indices, link, counters | Device model | Read and reconciled |
| Pending control command or mailbox request | Request slot in the device model | Executed, or answered from the stored reply |
| Policy, last mailbox reply, health counters | Retained record | Reloaded |
| Current transmit rates | Queue registers | Unchanged until the second allocation period. In the failed state, until the first pass (HLT-06) |
| Demand estimates, software timers | Nobody | Rebuilt |

## System guarantees

| ID | Guarantee |
| --- | --- |
| SYS-03 | A CPU restart causes no device reset, no link change, no change of host settings and no queue command. The failed state of HLT-04 is the only exception: it shows the link down and sets the transmit rates of HLT-06. |
| SYS-04 | A queue in RUN keeps moving packets during a CPU restart, at its last transmit rate. |
| SYS-05 | After a reset is reported complete the device writes no guest memory until DRIVER_OK. After a ring stop is reported complete it writes nothing for that queue until its next start. |
| SYS-06 | Every fetched RX or TX chain is returned exactly once, or counted as discarded by ABORT or FORCE. A chain discarded without a device reset is fetched again after RESUME. |
| SYS-07 | No host input makes the firmware access memory outside its own objects. |
| SYS-08 | No host input causes a CPU restart. |

## Packet accounting

At every quiescent point:

- RX: `received = delivered + Σ dropped[reason]`
- TX: `fetched = sent + TX_LENGTH + TX_LINK + TX_DISCARD`

| RX drop reason | Condition, first match wins |
| --- | --- |
| `LENGTH` | Frame shorter than 14 or longer than 1,518 bytes |
| `LINK` | Link down |
| `MODE` | Destination address rejected |
| `VLAN` | VLAN identifier rejected |
| `QUEUE` | Selected queue is not in RUN, or a device reset is requested |
| `NO_BUFFER` | Selected ring has no available chain |
| `RING_ERROR` | The next chain is malformed. The queue enters ERROR |
| `BUFFER_SIZE` | Chain shorter than 12 + frame length. The chain is returned with used length 0 |
| `DISCARD` | Delivery cancelled by ABORT or FORCE. A discarded chain counts here only, also if it is too short |

- **BEH-03** Each received frame increments exactly one of delivered or one drop counter.
- **BEH-06** A frame or chain is counted at one moment. RX received rises at the start of classification, and a drop without a chain counts at its end. TX fetched rises at the fetch. Every other counter and Q_BYTES rise when the chain ends.
- **BEH-04** A TX frame outside 14–1,518 bytes counts as TX_LENGTH, otherwise with the link down as TX_LINK. The link state counts when the frame is [ready](device-interface.md#limiter-and-wire) for the wire. In both cases the chain is returned normally. If it is discarded instead, it counts as TX_DISCARD only.

## Outside this contract

Packed rings, indirect descriptors, event index suppression, checksum and
segmentation offload, SR-IOV, RDMA, live migration, congestion control, receive
rate control, per-queue virtio reset, image signing, several firmware CPUs and
preemptive scheduling are excluded. [Image update](update.md) is an extension.
Results from the model say nothing about real hardware speed.
