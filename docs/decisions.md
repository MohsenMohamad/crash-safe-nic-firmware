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
