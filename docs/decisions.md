# Decisions

One row for each decision that a later reader might question. New rows go at the
end. A decision that replaces an old one names it.

| # | Date | Decision | Reason | Main alternative |
| ---: | --- | --- | --- | --- |
| 1 | 2026-12-25 | The explorer saves states only between firmware passes and replays the choices inside a pass | Inside a pass, part of the state is on the C call stack | Save the call stack too. Equal states would look different |
| 2 | 2026-12-25 | Rule VHU-07: three named functions order the access to guest rings | The guest runs in parallel. Even x86 can lose a notification without a full barrier | Leave the order outside the evidence |
| 3 | 2026-12-25 | Rule BEH-05: with a real guest, virtual time follows real time in steps of at most 1 ms, and a lag is cut to 100 ms | Watchdog, sweep and coalescing need time to pass when nothing happens | Advance time only on activity |
| 4 | 2026-12-25 | Rule VHU-08: a closed vhost-user connection counts as a device reset | The reset path and its bound of 40 ms already exist | End the device process |
| 5 | 2026-12-25 | Rule UPD-14: the boot stage of the update extension has its own boot ROM | A restart cannot damage code in a ROM | Reserve a part of the CPU RAM |
| 6 | 2026-12-25 | Rule FWK-04: the firmware modules have a fixed order without cycles | The first module table forced a cycle through `health` | Allow cycles and rely on review |
| 7 | 2026-12-25 | CCX-05 allows 95 ms for each further stuck control operation instead of 75 ms | 75 ms did not include the waits that the other bounds include | Assume an idle firmware loop |
| 8 | 2026-12-25 | RV32 is linked from stage 1 on, and Linux meets the real firmware at the end of stage 3 | Both risks were first met in stages 7 and 5 | Keep the late order |
| 9 | 2026-12-25 | Firmware, model and tests of a stage are written in separate roles | One author can put the same mistake into all parts | One author with outside partners only |
| 10 | 2026-12-25 | libFuzzer is used | CBMC is bounded, and the random host is not guided by coverage | CBMC and random tests only |
| 11 | 2026-12-25 | `-Wimplicit-fallthrough` is set for all C compilers | Clang accepts an unmarked fall-through with `-Wall -Wextra`. The capability test of the C subset showed it | Rely on GCC alone |
| 12 | 2026-12-25 | ruff, zizmor and gh-actions-lock are pinned by hash in `tools/versions.toml` | One list of versions, as the toolchain requires | A separate requirements file, which could differ |
| 13 | 2026-12-25 | A driver reload is an unbind and a bind in sysfs, and the guest image has no modules | `CONFIG_VIRTIO_NET=y` in the pinned Ubuntu kernel, so there is no module to remove | Another guest kernel. It would not be the stock one |
| 14 | 2026-12-25 | dash is the shell of the guest | The shell of BusyBox prefers its own small `ip` over the installed one | Full paths in every test |
| 15 | 2026-12-25 | The device takes virtio numbers from its own header. The unit tests drive it with a C file that uses the Linux headers | Two sources can disagree and show a mistake. `linux/virtio_ring.h` and `linux/virtio_net.h` do not compile as C++ | Linux headers on both sides |
| 16 | 2026-12-25 | Each guest test of stage 0 boots its own guest | A boot takes seconds, and no test can inherit the state of another. AUT-11 follows by itself | One guest per module, as the suite of stage 5 will have |
| 17 | 2026-12-25 | The project image is published from `main` only, by a workflow of its own, and no image is deleted. Pull requests build it or take it from their cache | A pull request cannot change what others run. The tag is the hash of the inputs, so three kept images would need a cleanup job with more rights | Publish from pull requests. Keep the last three images |
| 18 | 2026-12-25 | In the native build a CPU restart leaves the firmware by `longjmp`. `setjmp`, `longjmp` and the two access functions are in one C file of the model, so the jump crosses C frames only | No C++ frame or exception is involved, and the firmware has no heap that could leak. Tried with both compilers, with ASan and UBSan, at 92 points of a nested call. RV32 needs nothing: the runner sets the program counter | A second stack (more machinery for the sanitizers). Accesses without effect until the pass returns (the firmware would run on after its end) |
| 19 | 2026-12-25 | `firmware_pass` returns whether a handler ran, and the caller waits. In RV32 the caller executes `wfi` | No firmware frame is open while the CPU waits, so states can be saved there. No register is needed | A wait function called by the firmware |
| 20 | 2026-12-25 | Power-on counts as a CPU start for the pending bits | BOOT_COUNT is 1 and START_CAUSE has a power-on value, so it already counted as one | Pending bits 0 at power-on only |
| 21 | 2026-12-25 | Only TIMER passes sweep, and each of them arms the timer | The health table lets the watchdog find a lost TIMER event. Arming always is needed, because the clear can erase a timer that fired just before it | Check the age of the sweep in every pass |
| 22 | 2026-12-25 | The sweep compares with what the last service of the same event read, and QUEUE per queue | Reads by other handlers do not do the work of the event. One pending queue would hide the loss of another | One expected value per event, updated by every read |
| 23 | 2026-12-25 | Pass time is the first TIME_US read of a pass | Trace, feeding and timers then have one time that is visible at the boundary, without a tolerance | A tolerance in every check |
| 24 | 2026-12-25 | The 256 accesses of LOP-04 count the whole pass | The bound of 3.3 ms is 128 passes of 25.6 µs. With extra accesses per pass it would not hold | Count the handler only |
| 25 | 2026-12-25 | In the trace, `0xFF` means no queue, and a record is written before its count | Same convention as the event ring. Before, the byte and the order were open | Queue 0, which is a real queue |
| 26 | 2026-12-25 | `interface/` shares places, such as offsets and event numbers, but no values | A shared wrong value would pass every check. A wrong offset shows when compared with the tables | Separate headers for each role |
| 27 | 2026-12-25 | Qualification writes the defect patches from the frozen rows | A patch needs the source, which Verification does not read | Verification writes them after the firmware is merged |
| 28 | 2026-12-25 | Unrun frozen checks are ERROR with `NOT_RUN`, in a command outside `ci/jobs.txt` | The expectations can merge first with a green gate that claims nothing about them | A red gate until the firmware exists |
| 29 | 2026-12-25 | The stack depth limit of the RV32 image is 4,096 bytes | Initial choice. It leaves 61,504 bytes of the RAM for the state structure next to the largest image | No total limit, only frames |
| 30 | 2026-12-25 | A frozen stimulus stays inside the limits that `docs/spec` gives for it, and is checked against them before a row runs. One stimulus of stage 1 was outside them and is replaced | An impossible stimulus tests nothing, and its failure looks like one of the firmware or the device model | Let the device model accept it. The model would then differ from the specification |
