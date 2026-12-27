# Implementation plan

The [specification](spec/README.md) defines behavior. This file defines the
repository layout, the order of work, gates and stopping points. It holds no
results.

## Repository layout

| Path | Content |
| --- | --- |
| `interface/` | Declarations that the separate roles share: register offsets, firmware seam, test bench, observation record |
| `firmware/` | C sources, one file per module of the [firmware structure](spec/firmware.md#structure) |
| `firmware/rv32/` | Start code, linker script, memory functions, access functions of `interface/firmware_port.h` |
| `firmware/boot/` | Boot stage of the image update extension |
| `model/` | Device model |
| `adapter/` | Vhost-user connection, guest clock, ordered access to guest rings |
| `host/` | Checks of the record, random host, reference model, replay and shrinking. From stage 3 on the explorer of the small profile |
| `tests/unit`, `tests/reference`, `tests/checks`, `tests/directed` | GoogleTest: single functions of `adapter/`, tests of `host/reference`, self-tests of `host/checks`, witnesses of every level |
| `tests/rehearsal` | A small card with its firmware, written from the specification by verification. It tests the witnesses and the checks before the real parts exist, and closes no row |
| `firmware/tests`, `model/tests` | Tests of the authors. They close no row |
| `tests/rv32` | The runs that the job `rv32` records and repeats, and firmware images with a planted fault |
| `tests/cbmc` | Bounded checks |
| `tests/guest`, `tests/process`, `tests/selftest`, `tests/capability` | pytest: Linux guest, witnesses that need the device process, the test package itself, the installed tools |
| `tools/nict` | Python test package |
| `tools/guest` | Builds the guest image |
| `ci/` | `run.sh`, the job list `jobs.txt`, the container file and the scripts that build the image |
| `tests/defects` | One patch file for each planted defect |
| `tools/runner` | Ansible playbook |
| `tools/versions.toml`, `.github/workflows` | Version list, CI workflows and action lockfile |
| `docs/` | Specification, plans, [standards](standards.md), [decisions](decisions.md), bug files |

## Rules for every step

1. Write the expected results first. Commit the witnesses, reference rules and coverage bins of a step before its firmware code.
2. Keep the [roles](verification/plan.md#independence) separate: the firmware is written without reading the tests.
3. Build the smallest version that runs from request to visible effect. Extend it afterwards.
4. `ci/run.sh stage <n>` is the gate command. It runs every core row of the [witnesses](verification/witnesses.md) and [detectors](verification/detectors.md) whose Stage column is at most `n`, and the gate checks below.
5. A stage closes only when its gate passes on a clean checkout in the pinned container.
6. A step adds its CI jobs to `ci/jobs.txt` when it builds them.
7. A defect found later gets a regression test that fails before the fix. A wrong specification is corrected in the same change.

A check that is missing, skipped or timed out leaves the gate open.

## Stage 0: riskiest assumption first

| Step | Content |
| --- | --- |
| 0a | Container, build presets, one unit test, CI with `lint`, `gcc` and `clang` |
| 0b | Guest image. `tools/guest/build.sh` packs the pinned kernel, BusyBox, dash, `ip`, `ethtool` and a serial agent into an initramfs. It needs no module, because this kernel has `virtio_net` built in. The agent has its own serial line, runs one command at a time and returns output and exit code |
| 0c | [Device process with fixed answers](#fixed-answer-device) and no firmware. The gate test with a guest |

The vhost-user protocol is written in the project, because only the messages of
the [mapping](spec/host-interface.md#vhost-user-mapping) are needed. QEMU runs
without hardware virtualization:

```text
qemu-system-x86_64 -M q35,memory-backend=m -m 512 -accel tcg -cpu max -smp 2
  -object memory-backend-memfd,id=m,size=512M,share=on
  -kernel vmlinuz -initrd guest.img -append "console=ttyS0 panic=-1"
  -display none -monitor none -no-reboot -nic none -serial file:console.log
  -chardev socket,id=agent,fd=N -serial chardev:agent
  -chardev socket,id=c,path=nic.sock
  -device vhost-user-test-device-pci,chardev=c,virtio-id=1,num_vqs=9,vq_size=256,config_size=24
```

Gate: the stock `virtio_net` driver binds to the device, 100 of 100 pings pass,
`ip link set address` arrives as command 1/1, and traffic works after a driver
reload. The capability tests of the installed tools pass, including their
negative cases. *Reload* means unbind and bind in sysfs here and in later stages,
because a built-in driver cannot be removed. Both run the driver's own remove and
probe functions, as removing and inserting a module does.

`ci/run.sh guest-smoke` runs the gate test with the guest. `selftest` plants a
lost ping reply, a wrong MAC byte, a device that is silent after the reload, a
killed QEMU and a crashed device, and expects the intended check to catch each.

If this gate fails, the project stops and the host interface is redesigned.

### Fixed-answer device

`adapter/fixed_device` offers the features and the configuration space of the
[host interface](spec/host-interface.md) and answers ARP and ping as 10.0.0.2.
The guest is 10.0.0.1/24. It writes what it observes to a file, one JSON object
per line. Stage 3 replaces it with the device model and the firmware. The message
parser, the guest memory, the rings and the order functions stay.

It misleads the guest in these ways, so nothing but this gate may rely on it:

- Every control command returns OK and changes nothing. Filters, VLANs, RSS, queue pairs and coalescing have no effect, and every frame arrives on queue pair 0.
- MAC_ADDR_SET does not change the configuration space, so the guest sees the factory address again after a reload.

VHU-01, VHU-03 and VHU-06 are complete. VHU-04 and VHU-05 have nothing to wait for,
because no DMA is ever in flight and no setting exists. For the same reason VHU-08
unmaps at once. VHU-02 waits for the firmware in stage 3. The rows `W-VHU-*`
belong to stages 3 and 5 and are not claimed here.

## Stage 1: loop

| Step | Content |
| --- | --- |
| 1a | Registers, virtual clock, start sequence, trace, and the LINK event end to end |
| 1b | All events, timers, sweep, watchdog, injected CPU restart |
| 1c | RV32 compile and link with start code and linker script. Size and stack limits. The binary runs from the [follow-up of stage 2](#stage-2-follow-up-time-and-tools) on |

Gate: the longest wait of a pending event under a saturating load is within
LOP-02. A lost event of every kind except TIMER is served again after the next
sweep. Health reports follow in stage 4.

The *saturating load* sets each event bit again right after the access that
cleared it, for QUEUE the bit of virtqueue 0. It lasts 100 ms from the end of the
start sequence. The wait runs from the setting of a clear bit to the write that
serves it. It is at most 32 passes that run a handler. No pass has more than 256
accesses, so the wait is also within 0.85 ms of virtual time.

Order: contract, frozen expectations, then firmware and device model in parallel,
then qualification. The [handoffs](handoff/README.md) give the scope of each.

### What exists in stage 1

The modules `store`, `report`, `settings` and `qos` do not exist yet. Of the start
sequence, steps 1, 3 and 4 are complete. Step 2 only handles the trace, step 5 is
left out, and step 6 writes 1. The retained record, the panic record and the
event ring are not touched.

| Event | Module | Handler in stage 1, after the clear | Added in stage |
| --- | --- | --- | --- |
| FATAL | `health` | Reads ERR_STICKY. If it is not 0, writes back the bits read and requests an early sweep | 4: MISUSE |
| HOST | `dev` | Reads HOST_STATE | 3: reconcilers, reset |
| QUEUE | `queue` | Reads Q_STATE and Q_HOST of each served queue | 3: reconcilers |
| CTRL | `ctrl` | Reads CC_STATE and CC_SEQ | 2: execution |
| TABLE | `ctrl` | Reads TBL_OLDEST and TBL_GEN | 2: steps 4 and 5 |
| TIMER | `core` | [Sweep](spec/firmware.md#sweep), then arms the timer | 3: deadlines. 6: allocator |
| MBOX | `mgmt` | Reads MB_STATE | 6: requests |
| LINK | `dev` | Reads LINK_STATE and LINK_RATE, applies LNK-01 | 4: failed state. 6: LNK-02 |

FATAL, HOST and LINK also write their trace record. A request that no handler can
answer yet stays in its slot. It causes no further pass, because the sweep expects
what the last service read. Later stages add actions behind these reads and
change none of them.

A check of stage 1 stays valid in every later stage. It therefore never requires
that an action of a later stage is absent, and uses only stimuli to which later
handlers do not answer with such an action, or accepts that action.

The device model of stage 1 has the global registers except RESET_DONE, CC_DONE,
MB_DONE and EVT_HEAD, and Q_STATE, Q_HOST, TBL_GEN, TBL_OLDEST and the retained
RAM. Q_STATE stays DISABLED. Any other access is recorded as a fault.

### Limits of the RV32 image

| Quantity | Limit | Basis | Measured by |
| --- | ---: | --- | --- |
| Frame of one function | 256 bytes | [Compiler flag](toolchain.md#compiler-flags) | Compiler |
| Code, constants and initialized data | 65,472 bytes | Largest payload of the [image update](spec/update.md) | Loadable bytes in the ELF file |
| Stack depth | 4,096 bytes | Initial choice: 16 frames at their limit | Largest sum of frames on a path of the call graph, from the entry point |
| All of it with the state structure | 128 KiB | CPU RAM | Linker script, which reserves the stack |

A function without a known frame size, a cycle or an indirect call makes the stack
depth unknown, which fails. [AUT-44](automation.md#ci-tiers) limits the growth.

## Stage 2: settings

Tests write the command slot of the device model directly until stage 3.

| Step | Content |
| --- | --- |
| 2a | Settings bank and VLAN_ADD end to end |
| 2b | All other commands, with their CBMC checks |
| 2c | Receive classification and the reference model |
| 2d | Random host with replay files and shrinking |

Gate: the CBMC checks of the settings pass at the bounds of the [verification
plan](verification/plan.md#bounded-model-checking). The random host reaches every
bin of the coverage crosses X-01 and X-03 at least 10 times in each profile where it
exists, summed over the [change set](verification/plan.md#random-host).

Order: contract, frozen expectations with the reference model and the bounded
checks, then firmware, device model and random host in parallel, then qualification.
The [handoffs](handoff/README.md) give the scope of each.

### What exists in stage 2

| Part | In stage 2 | Later |
| --- | --- | --- |
| Module `settings` | Edits the open bank, BEGIN, COMMIT | 3: DEFAULTS |
| Module `ctrl` | All six steps of the [execution](spec/firmware.md#control-command-execution), in CTRL and TABLE passes, for all ten commands, with trace records 4 and 5 | |
| Module `dev` | The two table sizes in step 1 of the start sequence | 3: reconcilers, reset |
| Sweep | *Not equal while a command waits* for TABLE, *empty after CC_DONE* for CTRL | 3: queues, a waiting reset |
| Other modules, handlers and start steps | As in [stage 1](#what-exists-in-stage-1) | |
| Registers and memory of the device | Added: CC_DONE, TBL_CTL, the settings window, the control command window, bits 1 and 3 of ERR_STICKY set by the device itself | 3: RESET_DONE, queue registers, counters. 4: EVT_HEAD, event ring. 6: MB_DONE, mailbox |
| Receive path of the device | From the arrival to the end of classification. The result is a queue pair, or LENGTH, LINK, MODE or VLAN | 3: delivery, QUEUE, NO_BUFFER and the other reasons, counters |
| Host side | Slot written directly, configuration space read, packets | 3: rings, notifications |

DEFAULTS works in the device, and no firmware uses it before stage 3. A write of
TBL_CTL with an unlisted value is ignored.

**Slot.** `post_command` fills the slot as a fetch would do later. It raises CC_SEQ,
sets CTRL and touches no guest memory. The status byte is the value in CC_DONE, and
*visible to the host* means the access that writes it. The call stays as an injection
in later stages, while the control queue is not in RUN.

**Packets.** The test gives each frame its bytes, its arrival and the length of its
classification. The frame holds its generation until the classification ends, because
delivery does not exist yet. So a slow classification is a real reason for the wait in
step 4 or 5. The injected old generation of stage 1 stays available.

**Restart.** The device discards an open transaction (DEV-03) and keeps bank, slot and
TBL_GEN. The firmware forgets a waiting execution and starts it again from the slot.
This follows from the rules and exists from stage 2 on. The proof belongs to stage 4,
with the restart sweep. Stage 2 claims nothing about it.

## Stage 2 follow-up: time and tools

Two tools and one correction, before the queues make everything larger. It starts
after stage 2 has closed.

| Step | Content |
| --- | --- |
| 2e | The job `rv32` also runs the image. It repeats recorded runs of the native build, compares every device access and counts the instructions of each pass |
| 2f | [Computing time](#computing-time) gets a limit that fits the deadlines. Contract, checks, firmware, then the end of the transition |
| 2g | `nict trace` prints the 256 trace records as a readable timeline, next to the device's own record if there is one |
| 2h | `docs/bugs/` with the first two or three files, and a list of every real mistake so far: what it was, in which part, and what found it |

Gate: both builds make the same device accesses on the recorded runs. A pass over
its time limit fails the job, shown by a sample that is too slow. The timeline gives
the right text for the example record of the
[specification](spec/firmware.md#trace-and-panic-record), for a trace that has wrapped
and for one that a CPU restart cut off. A damaged trace is reported, never guessed at.

A bug file says plainly where the mistake was. The first one is [decision
33](decisions.md), a mistake in the specification and not in the firmware. Invented
bugs are not allowed.

### Computing time

Virtual time leaves out the time in which the CPU computes. The rules for it are in
the [specification](spec/firmware.md#computing-time): every 4th pass rotates, and a
pass costs at most 100 µs. So an event waits at most 3.3 ms with computing time
included, no deadline changes, and no promise to the host or the client gets weaker.

| | Longest pass | Passes, with the one that sets the event | Longest wait |
| --- | ---: | ---: | ---: |
| Rules of stage 2, computing left out | 25.6 µs | 129 | 3.3 ms |
| Rules of stage 2 with 20,000 instructions | 225.6 µs | 129 | 29.1 ms |
| Measured after stage 2 | 127.4 µs | 129 | 16.4 ms |
| **Rules now** | **100 µs** | **33** | **3.3 ms** |

Two commands were over the limit after stage 2: RSS_CONFIG with 127.4 µs and a full
MAC_TABLE_SET with 126.4 µs. The [page of the computing time](timing.md) shows what every
pass costs now.

The checks and the firmware could not change in one pull request, because their
[roles](verification/plan.md#independence) are separate. The CMake target property
`NIC_ROTATION` of `firmware` kept `main` green in between:

| Order | Pull request | Rotation | Limit of 100 µs |
| ---: | --- | --- | --- |
| 1 | Contract | Firmware and checks still used 16 | Not checked |
| 2 | [Checks](handoff/follow-up-checks.md) | Without the property the checks expected 16. With the value 4 they expected 4 | Measured and shown. It failed the job only with the property |
| 3 | [Firmware](handoff/follow-up-firmware.md) | Changed to 4 and set the property | In force |
| 4 | Checks again | The rule for 16 and the property were removed | In force |

`docs/timing.md` shows the longest measured pass of each handler. Its
[format](automation.md#computing-time) is fixed. The [board](#board-a-real-cpu) tests
the assumption of the reference CPU later.

## Stage 3: queues

| Step | Content |
| --- | --- |
| 3a | Rings, DMA with latency, transmit limiter with a fixed rate, START |
| 3b | Linux joins. The connection of stage 0 meets the real device model and firmware, with the guest clock and the order functions. The guest boots, pings and changes its MAC address |
| 3c | STOP, ABORT, FORCE, RESUME, recovery, malformed rings |
| 3d | Host reset and the race table. The driver reload joins the guest test |
| 3e | Coalescing |
| 3f | Exhaustive exploration of the small profile. E1 first |
| 3g | Tools for finding a fault, below |

Linux comes this early because it is the only partner that does not share our reading
of the specification.

### Parts of stage 3

The stage is built in three parts, so that the first working queue meets Linux before
anything is built on top of it. Each part has its own frozen expectations. In each, the
device model is merged before the firmware.

| Part | Steps | Name |
| ---: | --- | --- |
| 1 | 3a, 3b | First queue |
| 2 | 3c, 3d | Life of a queue |
| 3 | 3e, 3f, 3g | Coalescing, exploration, tools |

The target property `NIC_PART` of `firmware`, `model`, `machine` and `adapter` is the last
part that the target contains completely. Missing means 0. With part 3 each of them gets
`NIC_STAGE` 3, and `NIC_PART` goes away.

### What exists in stage 3

| | Part 1 | Part 2 | Part 3 | Later |
| --- | --- | --- | --- | --- |
| Rings of the device | All of RNG-01 to RNG-16. Steps 1 to 8 of a [chain](spec/device-interface.md#chains-and-dma), all queues | | Coalescing | |
| Queue commands | START | STOP, ABORT, RESUME, RELEASE, FORCE | | |
| Queue states | DISABLED, RUN, ERROR | The other three | | |
| Notifications | For every returned chain, whatever the coalescing settings say | COA-05 | COA-01 to COA-04 | |
| Registers | RESET_DONE, all queue registers, counters | | | 4: EVT_HEAD, event ring. 6: MB_DONE, mailbox |
| Module `queue` | DISABLED to RUN, with the rates of QRC-04. No other command | The whole [table](spec/firmware.md#queue-reconciler), deadlines, recovery | | 4: reports. 6: rates of the allocator |
| Module `dev` | Feature check of HIF-03, reset step | | | 4: FEATURES event |
| Module `settings` | DEFAULTS | | | |
| Exploration | | | `save` and `restore` of a machine, the list of varying words of the firmware, the explorer in `host/explore` | 4: E4 |
| Trace records | 3 and 6 | | | 6: 7, 8, 10. 4: 9 |
| Connection to Linux | VHU-01 to 07, 09 and 10. One connection for the life of the process | Driver reload | | 5: VHU-08, VHU-11, pause and resume, link changes |
| Guest test | Boot, 100 pings, new MAC address | Reload | Runs with a packet capture | 5 |

**Reset in part 1.** A guest that starts sets the base of its control queue to 0, and VHU-05
turns this into a device reset although every queue is DISABLED. So the reset step exists
from the first part on. Resetting a queue that runs comes in part 2.

**Rate.** Until the allocator exists in stage 6, the minimum in QRC-04 is f = floor(C /
1,024): 9,765 kbit/s in the primary and 976 in the small profile. A TX queue sends about
800 frames of 1,518 bytes per second with it. This is enough for every guest test of this
stage.

**Connection.** `adapter/nic_device <socket> <record>` replaces the fixed-answer device in
the guest tests. It writes its [record](automation.md#record-of-the-device-process) and
answers ARP and ping as 10.0.0.2 at the far end of the wire. Until stage 5 the end of the
connection only switches every queue off and is recorded. No second connection is served, and
SIGTERM ends the process. `fixed_device` stays for the self-tests of the test package.

**Notifications in part 2.** The coalescing settings still count as 0. So each chain that is
returned in RUN or ERROR is due for a notification at once. Chains that are returned in
STOPPING wait, and HALTED sends one notification for all of them, unless a reset is
requested. Two chains that end after STOP give one notification, not two.

**Slot.** `post_command` stays, as an injection for a control queue that is not in RUN.
Nothing empties the slot of such a command at a reset, because no queue is aborted. So a
test does not combine the two: no `post_command` while a reset is requested, and no
`request_reset` while an injected command is in the slot. The firmware has no rule for it.

**Second reading.** Before the expected results of the race table are frozen, a
separate role that has not seen them works out the same cases from the virtio standard
and the register description. The two versions are compared. Each difference is settled
in the specification first.

**Mutation script.** A script makes small changes to the firmware and the device model,
one at a time, and reports which ones no test notices. It runs once at the end of each
stage, outside pull requests, and each survivor gets a reason or a new test. From here
on it replaces most defects planted by hand. Those for races and restarts stay, because
a small mechanical change rarely looks like one. The contract of the stage marks the
rows that it replaces.

### Tools for finding a fault

| Tool | Use |
| --- | --- |
| [Packet capture](automation.md#packet-capture) | The frames at the cable go to a pcap file with virtual timestamps. Wireshark and tcpdump open it |
| A shrunk failure in the documents | One long random run cut down to the few steps that cause the failure, with both replay files. A real failure if there is one. Otherwise a planted one, and the page says so |
| `docs/debugging.md` | The way from a red job to the cause: repeat, shrink, read the timeline and the packets, stop in GDB. It follows one example with real output |

Gate: every race has a passing witness in both event orders, except the parts
that need a CPU restart sweep. The exploration ends without a violation and
reports its state count and exclusions. The order functions of VHU-07 are
reviewed by hand, also in the compiled code. The guest test passes. The mutation
script has no survivor without a reason. The commands of `docs/debugging.md` run in
`selftest`.

## Stage 4: restart

| Step | Content |
| --- | --- |
| 4a | Retained record |
| 4b | Restart sweep over start, control commands, host reset and queue operations |
| 4c | Health table, failed state, writer of the event ring |
| 4d | Crash decoder. `nict crash` turns a panic record into function, file and line, and adds the last lines of the timeline |

Gate: for each of these operations, a CPU restart at every device access gives
the final state and acknowledgement of the uninterrupted run. Each health fault
is reported within its bound. An illegal instruction and a failed check, planted at known
lines of the RV32 image, are decoded to exactly these lines.

For the decoder the panic record also needs the return address and a part of the build
ID. The contract of this stage adds them. The decoder refuses an image that is not the
one that crashed.

*Stopping point A: a complete, smaller project.* Settings, queues, reset and
restart work and are verified in process. Linux has run only the smoke test of
step 3b, so support for an unmodified Linux guest is not claimed here.

## Board: a real CPU

Optional, after stopping point A. No other stage waits for it. Everything until here ran
on a PC. Now the same firmware sources run on a microcontroller, while the network card
stays the device model on the PC.

The board is a Raspberry Pi Pico 2. Its [RP2350](https://www.raspberrypi.com/products/rp2350/)
holds RISC-V and ARM Cortex-M33 cores, so one cheap board shows both. A debug
probe gives GDB access over SWD.

| Step | Content |
| --- | --- |
| Ba | Bring-up on the RISC-V core without a vendor library: start code, linker script, clock, serial port, first GDB session |
| Bb | The card over a wire. Each device access goes over the serial port to the device model, which answers it. Virtual time counts accesses and not the line, so a slow line changes no result |
| Bc | The ARM core. New start code, linker script and access functions. The firmware modules stay as they are |
| Bd | Cycles of each handler on both cores, without the time on the line, next to the assumption of the [reference CPU](spec/firmware.md#computing-time) |
| Be | Restart by the real reset line at random moments of a control command and of a record commit |

Gate: the same replay files give the same register trace on both cores as in the native
build. The cycle table is in `docs/timing.md`, and a handler above its limit is an open
fault. After 1,000 resets nothing confirmed is lost. CI builds both images. The board
itself runs by hand, and its report names board, commit and compiler.

## Stage 5: guest

| Step | Content |
| --- | --- |
| 5a | Vhost adapter with the pause, reload and close rules, completing the connection of step 3b |
| 5b | Python test package with results and artifacts |
| 5c | Guest suite. When a test fails, the evidence includes a kernel function trace of `virtio_net` and the packet capture |
| 5d | [Performance](#performance-with-linux) with Linux |
| 5e | Two guests, each with its own card and firmware, joined by a wire. One sends the other a file over TCP while both firmwares restart |
| 5f | `ci/run.sh demo`: one command boots the guest, restarts the firmware every second and shows ping, packets and the firmware timeline side by side |

Gate: every feature has a guest test that starts with a normal Linux command and
ends with an observation at the device. Pause, resume, reload, link change and
CPU restart under traffic pass. A new guest works after QEMU
was killed. A lost guest gives ERROR, not PASS. The file of step 5e arrives with the same
checksum.

### Performance with Linux

| Measured | Why |
| --- | --- |
| Longest gap in the traffic when the firmware restarts, next to the gap of a full device reset | This is what the design is for |
| Round-trip time: median, 99th percentile and maximum, with and without restarts | An average hides a stall |
| Packets per second for small and large frames | Shows where the adapter and the device model spend their time |

A profile then names the largest cost, one change reduces it, and the report keeps the
numbers and the profiles from before and after. The nightly job `performance` records the
trend. A shared machine is too noisy for a limit, so only the results that must hold at
any speed can fail it. The numbers describe this program on a named machine and say
nothing about real network hardware.

## Stage 6: management and bandwidth

| Step | Content |
| --- | --- |
| 6a | Mailbox and client, with a live view of queues, rates, events and fault counters. Restart sweep over policy changes |
| 6b | Allocator, with its properties on small values and random inputs |
| 6c | Control loop. Restart sweep over rate updates |

Gate: the allocation agrees with an exact rational reference within 1 kbit/s.
The loop meets QOS-20 to QOS-22 on their workloads.

*Stopping point B: the full core feature set in the native build.*

## Stage 7: RV32

The [follow-up of stage 2](#stage-2-follow-up-time-and-tools) already runs the image. This
stage completes the evidence for it.

Gate: the same replay files give the same register trace in both builds. A CPU
restart at every instruction of one retained commit and one control command
passes. Size, stack depth, accesses and computing time of every handler are within their
limits. The deepest stack seen in a run is not above the computed depth.

## Stage 8: infrastructure and campaign

| Step | Content |
| --- | --- |
| 8a | Results store, failure signatures, bisection, report |
| 8b | Extended witnesses and the complete planted-defect campaign |
| 8c | Own runner and weekly tier |
| 8d | First release: image, parts list and build attestation, from two builds with identical files |

Gate: every core and extended row passes, or has a written disposition. Two runs
of one defect get one signature. Every rule in the trace table has an executed
test. Rows of the image update are excluded.

*Stopping point C: the core project is complete.*

## Stage X: image update

Flash, boot ROM and boot stage, image session, trial and return, as defined in the
[extension](spec/update.md).

Gate: power loss at every flash operation and a CPU restart at every device
access of an update leave a bank that starts, with policy and host settings
unchanged.

**Signed images** are a second, optional step of this extension. The boot stage starts an
image only if its signature is good and its version is not older than the last confirmed
one. The code for the signature comes from a known library and is not written here. Its
contract comes first: it chooses the method by code size and time in the boot ROM, names
who is trusted with the key, and replaces the exclusion of image signing in the
[specification](spec/behavior.md#outside-this-contract).

Gate: an image with one changed bit, another key or an older version never starts, and
the old bank still does.

## Cuts

If the work must shrink, cut in this order and record the cut in the
specification: signed images, two guests, live view, the ARM core of the board, own
runner, performance with Linux, performance report, failure signatures, RV32 beyond a
smoke test, coalescing, control loop (keep the allocator).

The settings bank, the queue reconciler, the retained record, the restart sweep
and the random host stay. Without them the central guarantee cannot be shown.
