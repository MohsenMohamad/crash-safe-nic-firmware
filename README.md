# crash-safe-nic-firmware

**Pull the plug on the network card's brain, in the middle of live traffic. The packets should keep flowing, and nothing it confirmed may be lost.**

This project builds control firmware in C for a network card whose processor can
restart at *any* moment. The card is a C++ model, and an unmodified Linux guest
is meant to use it as its real network card. Python tests, random testing and CI
do their best to break it.

> **Status: stages 0 to 2 are done.**
> An unmodified Linux guest binds its stock driver to a device process with fixed
> answers and pings it. The firmware runs on the card model. It serves all eight kinds
> of event in a fair order, and it carries out all ten commands that change filters,
> VLANs, queue pairs, receive scaling and coalescing. Each one takes effect at a single
> point. The tests write these commands directly, because the card has no queues yet.
> `ci/run.sh stage 0`, `stage 1` and `stage 2` repeat the proofs.
> The next step is [stage 3](docs/plan.md#stage-3-queues), the queues.

```mermaid
flowchart LR
    G["Linux guest<br/>stock virtio_net driver"] <-->|vhost-user| M["Network card model<br/>C++23: queues, DMA, filters, limiters"]
    M <-->|registers and events| F["Control firmware<br/>C23, no heap"]
    F <-->|two checked copies| R[("Retained RAM")]
    C["Management client<br/>Python"] <-->|mailbox| M
    X(["Restart at any device access"]) -.-> F
```

## The one rule

Every operation reads durable state, makes **one atomic commit**, and only then
acknowledges.

| The CPU restarts | What happens |
| --- | --- |
| Before the commit | Nothing changed. The request is still there and runs again |
| Between commit and acknowledgement | The request runs again and gives the same result |
| After the acknowledgement | The result is already safe |

Meanwhile the card keeps moving packets at its last settings.

## What the firmware controls

- **Settings:** MAC, VLAN and multicast filters, receive scaling (RSS), interrupt coalescing
- **Queues:** start, stop, abort, and recovery from a DMA transfer that never finishes
- **Bandwidth:** guaranteed minimum, maximum and weight for each transmit queue
- **Resets and health:** host resets, watchdog, lost events, repeated crashes

## How it will be broken

| Method | Goal |
| --- | --- |
| Restart sweep | Restart the CPU after every single device access and compare the result |
| Exhaustive exploration | Try every event order in a reduced small configuration |
| Random host | Up to 30% illegal requests, damaged rings, counter wraparound, stuck DMA |
| Bounded proofs | CBMC on the parsers and the record commit |
| Planted bugs | 219 deliberate defects, each tied to the check that must catch it |
| Real Linux | Ping, reload, pause and reconfigure while the firmware restarts |

The plan has 161 rules and 315 exact test scenarios, and every rule is
[traced](docs/verification/trace.csv) to the scenarios that show it.

## Early evidence

Before this repository existed, a throwaway test bench tried out the design. Its
code is not used here, and it was run on a slightly earlier version of the
specification. It shows that the idea can work. It says nothing about firmware
in this repository.

| Throwaway experiment | Result |
| --- | --- |
| 618,000 random steps with frequent CPU restarts | No failure |
| Restart at each of 19,022 device accesses | No difference in the result |
| Real Linux guest, 1,500 pings during almost 300 restarts, small prototype only | None lost |
| Directed scenarios, 32 on the large and 29 on the small configuration | 2 failed on each: the trial firmware did not follow one late bandwidth rule |

## Find your way

| Read | To learn |
| --- | --- |
| [Specification](docs/spec/README.md) | What is built. Start with [behavior](docs/spec/behavior.md) |
| [Implementation plan](docs/plan.md) | Stages, gates and stopping points |
| [Verification plan](docs/verification/plan.md) | How correctness is shown, and what is not claimed |
| [Automation](docs/automation.md), [toolchain](docs/toolchain.md) | CI, results, tools and versions |
| [Standards](docs/standards.md), [decisions](docs/decisions.md) | Quality rules, and why things are as they are |
| [Contributing](CONTRIBUTING.md) | How a change gets in |

## Roadmap

- [x] Specification, implementation plan and verification plan
- [x] Stage 0: container, CI, Linux guest talks to a fixed-answer device
- [x] Stage 1: firmware loop with fair event service, on the card model
- [x] Stage 2: all settings commands, each applied at a single point
- [ ] Stages 3 and 4: queues, restart. **First complete milestone**
- [ ] Stages 5 and 6: full Linux guest suite, management, bandwidth control. **All core features**
- [ ] Stages 7 and 8: 32-bit RISC-V build, full campaign. **Core project complete**
- [ ] Extension: crash-safe firmware update
