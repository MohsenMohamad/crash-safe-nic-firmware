# NIC control firmware

This project builds control firmware for a network adapter, and a software model
of the adapter that runs it. An unmodified Linux guest uses the model as its
network card. The firmware CPU may restart at any device access, under traffic.
No acknowledged operation may be lost, and repeating one must change nothing.

Read in this order: behavior, device interface, firmware, implementation plan.
The other files are reference. Witnesses and detectors are lookup tables.

## Specification index

| File | Authority |
| --- | --- |
| [Behavior](behavior.md) | Commit rule, terms, profiles, time, ownership, system guarantees, packet accounting |
| [Host interface](host-interface.md) | Virtio subset, ring rules, control commands, classification, coalescing, reset, vhost-user mapping |
| [Device interface](device-interface.md) | Registers, events, queue states, settings bank, counters, races |
| [Firmware](firmware.md) | Loop, reconcilers, command execution, health, trace |
| [Transmit bandwidth](qos.md) | Policy, period, allocation, loop targets |
| [Management](management.md) | Mailbox, events, retained RAM and record |
| [Image update](update.md) | Extension. Flash, image session, boot record |
| [`interface/`](../../interface) | Declarations shared by firmware, device model and tests. The files above decide if they differ |
| [References](references.md) | Sources, versions and feasibility measurements |
| [Verification plan](../verification/plan.md) | Independence, levels, random engine, coverage, detector qualification |
| [Witnesses](../verification/witnesses.md) | Exact scenarios with expected results |
| [Detectors](../verification/detectors.md), [rule map](../verification/trace.csv) | Planted defects and false-alarm controls. Witnesses, checks and defects of each rule |
| [Automation](../automation.md), [toolchain](../toolchain.md) | Test package, CI, results, triage, runner. Tools, versions, language subsets |
| [Standards](../standards.md), [decisions](../decisions.md) | Quality rules for every change. Reasons for design choices |
| [Bugs](../bugs/README.md) | Real mistakes so far, how they were found and what catches them now |
| [Implementation plan](../plan.md) | Stages and gates |

Rules with an ID, tables, numbered steps and state tables are normative. An ID
is the unit of traceability and is defined once. `nict rules` extracts all IDs
and compares them with `trace.csv`. If two files disagree, the file with
authority over the topic decides, and the disagreement is a specification
defect.

Numbers without a stated reason are initial choices. All numbers are design
limits or targets unless a sentence names a measurement.
