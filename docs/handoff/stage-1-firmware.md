# Stage 1: firmware

Write the firmware loop from the specification. Read the [common
rules](README.md) first. The frozen expectations are merged before you start.

## Scope

- [What exists in stage 1](../plan.md#what-exists-in-stage-1): nine modules, their handlers, and the steps of the start sequence. Nothing of a later stage, also not as an empty function.
- Rules: FWK-01 to 04, LOP-01 to 06, STA-01, STA-02, DEV-05, LNK-01, TRC-01 for the trace, HIF-01 for the offered features.
- [Loop, sweep and start](../spec/firmware.md#loop), [registers and events](../spec/device-interface.md), [retained RAM layout](../spec/management.md#retained-ram-layout).

## Deliver

1. `firmware/`: one source and one header for each module, and the CMake library `firmware`. It implements `interface/firmware_port.h` and `interface/firmware_units.h`, with the firmware flags of the [toolchain](../toolchain.md#compiler-flags).
2. `static` in `ci/jobs.txt` and in the workflow, in the same pull request. The job itself exists.
3. In a second pull request `firmware/rv32/`: start code, linker script, access and memory functions, the job `rv32`, and `baseline.toml`. The job checks the [limits](../plan.md#limits-of-the-rv32-image) and shows with samples that each limit can fail. The binary is linked and measured, and not run.

## Points that follow from the rules

- Both builds compile the same module sources, without a condition on the build. Only `firmware/rv32` differs. Its entry point sets the stack pointer, calls `firmware_start`, then `firmware_pass` in a loop, with `wfi` after `false`.
- A module cannot include `core`, so it gets its part of the state structure as an argument.
- An access can be the last thing that a CPU start does. Nothing may depend on code after it.
- Dispatch with direct calls. A function pointer would need a listed target set and makes the stack depth unknown.
- After a mismatch in step 1 a pass is one write of WDOG_FEED, and `firmware_pass` returns `false`.
- The native objects may need only the two access functions and `memcpy`, `memmove`, `memset`, `memcmp`.

Free choices: where a pass reads TIME_US for the first time, the order of reads
within a sweep, whether HOST_STATUS is written when it already has the value, and
everything inside a module.

## Checked by

`gcc`, `clang`, `sanitize`, `static` and `rv32`. Tests of your own go to
`firmware/tests`, with a scripted device behind the two access functions. Do not run
`directed` or `stage 1`: qualification does, and reports a failure as rule,
stimulus, expected and actual result.
