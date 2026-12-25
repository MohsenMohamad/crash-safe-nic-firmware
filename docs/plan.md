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
| `host/` | Checks of the record, random host, reference model, replay and shrinking |
| `tests/unit`, `tests/checks`, `tests/directed` | GoogleTest: single functions of `adapter/`, self-tests of `host/checks`, witnesses of every level |
| `firmware/tests`, `model/tests` | Tests of the authors. They close no row |
| `tests/cbmc` | Bounded checks |
| `tests/guest`, `tests/selftest`, `tests/capability` | pytest: Linux guest, the test package itself, the installed tools |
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
| 1c | RV32 compile and link with start code and linker script. Size and stack limits. The binary runs from stage 7 on |

Gate: the longest wait of a pending event under a saturating load is within
LOP-02. A lost event of every kind except TIMER is served again after the next
sweep. Health reports follow in stage 4.

The *saturating load* sets each event bit again right after the access that
cleared it, for QUEUE the bit of virtqueue 0. It lasts 100 ms from the end of the
start sequence. The wait runs from the setting of a clear bit to the write that
serves it. It is at most 128 passes that run a handler. No pass has more than 256
accesses, so the wait is also within 3.3 ms.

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

Gate: the CBMC checks pass at the bounds of the [verification
plan](verification/plan.md). The random host reaches every bin of the coverage
crosses X-01 and X-03 on its seed list.

## Stage 3: queues

| Step | Content |
| --- | --- |
| 3a | Rings, DMA with latency, transmit limiter with a fixed rate, START |
| 3b | STOP, ABORT, FORCE, RESUME, recovery, malformed rings |
| 3c | Host reset and the race table |
| 3d | Coalescing |
| 3e | Exhaustive exploration of the small profile. E1 first |
| 3f | Guest smoke test. The connection of stage 0 is joined to the real device model and firmware, with the guest clock and the order functions |

Gate: every race has a passing witness in both event orders, except the parts
that need a CPU restart sweep. The exploration ends without a violation and
reports its state count and exclusions. The order functions of VHU-07 are
reviewed by hand, also in the compiled code. The guest smoke test passes.

## Stage 4: restart

| Step | Content |
| --- | --- |
| 4a | Retained record |
| 4b | Restart sweep over start, control commands, host reset and queue operations |
| 4c | Health table, failed state, writer of the event ring |

Gate: for each of these operations, a CPU restart at every device access gives
the final state and acknowledgement of the uninterrupted run. Each health fault
is reported within its bound.

*Stopping point A: a complete, smaller project.* Settings, queues, reset and
restart work and are verified in process. Linux has run only the smoke test of
step 3f, so support for an unmodified Linux guest is not claimed here.

## Stage 5: guest

| Step | Content |
| --- | --- |
| 5a | Vhost adapter with the pause, reload and close rules, completing the connection of step 3f |
| 5b | Python test package with results and artifacts |
| 5c | Guest suite |

Gate: every feature has a guest test that starts with a normal Linux command and
ends with an observation at the device. Pause, resume, reload, link change and
CPU restart under traffic pass. A new guest works after QEMU
was killed. A lost guest gives ERROR, not PASS.

## Stage 6: management and bandwidth

| Step | Content |
| --- | --- |
| 6a | Mailbox and client. Restart sweep over policy changes |
| 6b | Allocator, with its properties on small values and random inputs |
| 6c | Control loop. Restart sweep over rate updates |

Gate: the allocation agrees with an exact rational reference within 1 kbit/s.
The loop meets QOS-20 to QOS-22 on their workloads.

*Stopping point B: the full core feature set in the native build.*

## Stage 7: RV32

Runner on the CPU emulator, for the binary that stage 1 links.

Gate: the same replay files give the same register trace in both builds. A CPU
restart at every instruction of one retained commit and one control command
passes. Size, stack depth, accesses and instructions per handler are reported
and are within LOP-04.

## Stage 8: infrastructure and campaign

| Step | Content |
| --- | --- |
| 8a | Results store, failure signatures, bisection, report |
| 8b | Extended witnesses and the complete planted-defect campaign |
| 8c | Own runner and weekly tier |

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

## Cuts

If the work must shrink, cut in this order and record the cut in the
specification: own runner, performance report, failure signatures, RV32 beyond a
smoke test, coalescing, control loop (keep the allocator).

The settings bank, the queue reconciler, the retained record, the restart sweep
and the random host stay. Without them the central guarantee cannot be shown.
