# Crash-safe NIC firmware

A network card has a small processor of its own, and that processor runs firmware.
When the firmware crashes, the way out is often to reset the whole card. Traffic
stops, and everything the card was told has to be set up again.

This project is firmware that is meant to do better. It should be able to crash at any
moment, start again and carry on, while the card keeps moving packets. Whatever it has
confirmed to the operating system must still be true afterwards.

The firmware is written in C. The card is a simulation in C++, so a test can crash the
firmware at one exact point and look at what is left. The computer that uses the card
is an ordinary Linux system with the driver it already has.

```mermaid
flowchart LR
    L["Linux<br/>with its own driver"] <-- "packets and commands" --> C["Simulated network card<br/>C++"]
    C <-- "registers and events" --> F["Firmware<br/>C"]
```

**This is work in progress.** Linux boots with the card and its firmware, and its pings
are answered. Surviving a crash under traffic is designed but not proven.

## How it survives a crash

The card moves the packets by itself. The firmware only makes the decisions, such as
which addresses to accept. So the traffic does not have to stop when the firmware does.

The harder part is a crash in the middle of a change. Say Linux asks the card to accept
one more VLAN. The firmware prepares the new settings in a spare copy, switches the card
over to that copy with a single write, and only then answers "done". The request stays
in the card until that answer.

- After a crash before the switch, nothing has changed yet.
- After a crash between the switch and the answer, the new settings are already in use.

In both cases the request is still there. The restarted firmware does it again and ends up
with the same settings. The [specification](docs/spec/behavior.md) has the exact rules.

## What works today

- The firmware runs on the simulated card and carries out all ten settings commands. They
  cover MAC addresses, VLANs, the number of queues, how packets are spread over them, and
  how often the card interrupts.
- An unmodified Ubuntu kernel uses the simulated card with its normal driver. The firmware
  starts the packet queues and carries out the commands that the driver sends, and pings
  are answered. The driver can be stopped and started again.
- The firmware also compiles for a 32-bit RISC-V processor. That version runs in an
  emulator, where it must talk to the card exactly as the normal one does.

Next, the packet queues learn to interrupt Linux less often. Then comes the test the
project is named after: crash the firmware at every single access to the card, and compare
the result with a run that never crashed. The [plan](docs/plan.md) has all the steps.

## Try it

You need Git and Docker on an x86-64 Linux machine. The first run builds a container with
all the tools, which takes a few minutes and about 3 GB of disk space.

```sh
git clone https://github.com/MohsenMohamad/crash-safe-nic-firmware
cd crash-safe-nic-firmware

# Boot Linux in a virtual machine and let it ping through the card
ci/run.sh guest-smoke

# Send the firmware long random runs of good and broken commands
ci/run.sh random change
```

After that, each of them takes about a minute. The last line is the result, for example
`guest-smoke: 18 PASS in 44 s, exit 0`.

## How it is tested

The expected results are written from the specification before the firmware code, and the
firmware is written without looking at the tests. That way a mistake in the code is not
simply copied into its test.

Random runs mix good commands, broken commands and packets, and a second, independent
implementation of the rules checks every answer. A failing run is saved and cut down to
the few steps that still cause the failure. The code that validates commands is also
checked with [CBMC](https://www.cprover.org/cbmc/), which covers every input up to a fixed
size instead of a sample.

To find out whether the tests are any good, bugs are planted on purpose. There are about
60 so far, and each has to be caught by the test that was meant to find it.

## Where to look

- [`firmware/`](firmware): start with the main loop in [`core.c`](firmware/core.c).
  [`ctrl.c`](firmware/ctrl.c) carries out the settings commands.
- [`model/`](model): the simulated card.
- [`host/`](host) and [`tests/`](tests): the random runs, the independent rules and all
  other tests.
- [`docs/`](docs): the [specification](docs/spec/README.md), the
  [test plan](docs/verification/plan.md) and the reasons behind the
  [design decisions](docs/decisions.md). [From a red job to the cause](docs/debugging.md)
  follows one failure through all the tools.

To change something, read [CONTRIBUTING](CONTRIBUTING.md) first.
