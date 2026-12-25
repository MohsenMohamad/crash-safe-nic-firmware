# References and feasibility record

## Sources

| Key | Source | Used for |
| --- | --- | --- |
| VIRTIO | [Virtio 1.3, Committee Specification Draft 01](https://docs.oasis-open.org/virtio/virtio/v1.3/virtio-v1.3.html), §2.1, 2.2, 2.4, 2.7, 4.1.4.3, 5.1 | Status, reset, split rings, network device |
| UAPI | [Linux 6.8 `virtio_net.h`](https://raw.githubusercontent.com/torvalds/linux/v6.8/include/uapi/linux/virtio_net.h) | Constants on the test side |
| DRIVER | [Linux 6.8 `virtio_net.c`](https://raw.githubusercontent.com/torvalds/linux/v6.8/drivers/net/virtio_net.c) | Behavior of the stock driver |
| VHOST | [vhost-user protocol, QEMU 10.2.0](https://raw.githubusercontent.com/qemu/qemu/v10.2.0/docs/interop/vhost-user.rst) | Messages and ring stop rules |
| QDEV | [QEMU 10.2.0 generic device](https://raw.githubusercontent.com/qemu/qemu/v10.2.0/hw/virtio/vhost-user-base.c) | Properties, message order |
| UNICORN | [Unicorn engine](https://www.unicorn-engine.org/) | RV32 execution inside the model |
| CBMC | [CBMC](https://www.cprover.org/cbmc/) | Bounded checks of C functions |
| FILL | [Routing Games with Progressive Filling](https://arxiv.org/pdf/1308.3161) | Background on weighted filling. The allocator with minimum, maximum and integer rounding is this project's own |
| FBNIC | [Linux fbnic documentation](https://docs.kernel.org/networking/device_drivers/ethernet/meta/fbnic.html) | Example of control firmware with two images and heartbeat |
| MCUBOOT | [MCUboot design](https://docs.mcuboot.com/design.html) | Test images and confirmation |
| SIMBRICKS | [SimBricks](https://arxiv.org/pdf/2012.14219) | Prior work: simulated adapters with unmodified drivers |
| CX7 | [ConnectX-7 firmware fix history](https://networking-docs.nvidia.com/connectx7fwrn/28472682lts/bug-fixes-history) | Public examples of queue, reset and rate-limit defects |

## Prior work

SimBricks connects unmodified guests to simulated adapters.
[bcm5719-fw](https://github.com/meklort/bcm5719-fw) is an open replacement
firmware for one adapter and has a simulator directory. This project differs by
its subject: control firmware with crash recovery, and its verification. It does
not claim to be the first firmware with a simulator.

## Feasibility measurements

A disposable prototype answered the main questions that could have changed the
design. It is not part of the implementation and is not evidence for any
requirement. Every answer holds for the stated trial only.

Setup: Ubuntu 6.8.0-163 guest kernel without changes, QEMU 10.2.1 with software
CPU emulation, a two-core virtual machine, firmware logic of about 70 dense C
lines.

| Question | Observation |
| --- | --- |
| Does the stock driver accept a separate process as its device? | Yes, with `vq_size=256`. With QEMU 8.2.2 the ring size is fixed at 4 and transmission stalls |
| Do its control commands reach the firmware? | Yes: RX mode, MAC table, MAC address, VLAN, queue pairs, RSS and coalescing |
| Does traffic continue when the firmware restarts? | 1,500 of 1,500 pings of 1,400 bytes at 50 per second were answered during 299 restarts. The same without restarts |
| Does a restart during a pending command hang the guest? | Not in one trial. A command held for 1.5 s completed after the restart |
| Can a pause be told apart from a driver reload? | In one trial each, by the control queue base index: 39 after a pause, 0 after a reload. VHU-05 has a known limit |
| Does the guest see link changes? | Yes, in both directions |
| Can the same source run as RV32 inside the model? | Yes, under Unicorn 2.0.1. About 3,000 operations/s, against about 250,000 native |
| Does a single retained copy survive a CPU stop at a random instruction? | No: 472 of 524 stops lost the settings. With two slots: 0 lost and 0 mixed in 537 |
| Can bounded checking handle a parser? | The prototype MAC table parser with commands up to 120 bytes took 0.6 s with CBMC 5.95.1. A planted 32-bit wrap was found |
| Can bounded checking handle the allocator? | No result within 150 s for four queues with 8-bit values. Exhaustive small values and random tests are used instead |

The allocator was also run on random inputs in separate scripts: no violation of
QOS-10 or QOS-11 in about 300,000 cases.
