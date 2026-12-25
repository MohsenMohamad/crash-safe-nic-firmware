# Stage 1: device model

Write the device model from the specification. Read the [common rules](README.md)
first. The frozen expectations are merged before you start.

## Scope

- The registers that [stage 1](../plan.md#what-exists-in-stage-1) lists, for both profiles, with every access rule and power-on value of the [device interface](../spec/device-interface.md). Anything else is a recorded fault.
- Rules: BEH-01 and BEH-02 under the test clock, DEV-01 to DEV-06, QUE-01 for host-enable changes, FWK-01 for the pattern.
- The watchdog, SW_RESTART and PANIC, each with its START_CAUSE. The contents of the retained RAM come from the seed.
- Not in stage 1: queues that move data, DMA, settings, the guest clock, host notifications, the RV32 runner.

## Deliver

1. `model/` with the CMake library `model`, which implements `make_device` of `interface/testbench.hpp` and links without firmware.
2. The CMake library `machine`, which implements `make_machine` and the two access functions of `interface/firmware_port.h`. It leaves the firmware functions undefined. The executable adds `firmware`.
3. The observer of `interface/observation.hpp`.

## Points that follow from the rules

- One C file holds `setjmp`, `longjmp` and the two access functions. It calls the C++ model, gets back whether the CPU restarts, and jumps only after that call has returned. Functions called from C are `noexcept`.
- Before every CPU start, also the first, the state structure is filled with the pattern.
- The watchdog can expire at an access or while the CPU waits. An expiry due at the time of an access comes before that access.
- A record entry goes to the observer at once and is not stored. A test can run for seconds of virtual time.
- An entry states what happened. A lost event is recorded when the bit is left out, not when the test asks for it.
- Keep all state that changes in one object that can be copied. Stage 3 saves and restores it between passes.
- The same calls give the same record in every run: no container with an unstable order, no real time.

Free choices: everything inside `model/`, and whether a HW_ID or a version is
stored or computed.

## Checked by

`gcc`, `clang` and `sanitize`. Tests of your own go to `model/tests`. A small
stand-in that implements the firmware side of `interface/firmware_port.h` replaces
the firmware there. It must show a restart at an access, between accesses and
during a wait. Do not run `directed` or `stage 1`: qualification does, and reports
a failure as rule, stimulus, expected and actual result.
