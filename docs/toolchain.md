# Toolchain

This file fixes the tools, their versions, the language subsets and the compiler
flags. A *capability test* is a small check that a tool does what this project
needs. It has a case that must pass and a planted fault that must be caught.

## Baseline

Every job runs in one container image based on Ubuntu 26.04 LTS. GitHub also
offers [`ubuntu-26.04` hosted
runners](https://docs.github.com/en/actions/reference/runners/github-hosted-runners).
The container is still used, because a hosted runner image changes over time and
does not contain the test tools.

Packages come from the Ubuntu archive at snapshot `20261224T000000Z`. Versions
newer than the archive are used only when a requirement needs them. None does.

On 24 December 2026 newer upstream releases existed for CBMC (6.11.0), QEMU
(11.2.0), GoogleTest (1.18.0) and cppcheck (2.23.1). Each is a candidate for the
[update procedure](#update-procedure) when its changes solve a problem of this
project.

| Tool | Version | Purpose | Why this one |
| --- | --- | --- | --- |
| GCC | 15.2.0 | Native build, `-fanalyzer` | Distribution default. The archive's GCC 16 is a pre-release snapshot |
| Clang, clang-tidy, clang-format | 21.1.8 | Second compiler, coverage with MC/DC, fuzzing with libFuzzer, lint | Distribution default. Clang 22 adds nothing needed here |
| libstdc++ | 15.2.0 | C++ library for both compilers | One library, so both builds behave alike |
| riscv64-unknown-elf-gcc | 14.2.0 | RV32 firmware | Packaged bare-metal compiler with RV32 support code |
| CMake, CTest, Ninja | 4.2.3, 4.2.3, 1.13.2 | Builds, presets, test discovery | One preset per build variant |
| GoogleTest | 1.17.0 | Firmware and model tests | One framework for C and C++, with parameters and XML output |
| GDB | 17.1 | Stops a run at a register access, see [debugging](debugging.md#stop-in-gdb) | Distribution default |
| CBMC | 6.6.0 | Bounded check of C functions | Covers all inputs up to a bound |
| ccache | 4.12.3 | Objects of files that did not change | Distribution default. It hashes the source, the headers and the command |
| ctcache | c56963d2ae8f | Results of clang-tidy for files that did not change | The version is the start of its SHA-256. Release 1.2.0 cannot hash comments in macros, so a later commit is installed by hash |
| cppcheck | 2.19.0 | Static analysis of C | Independent of both compilers |
| Unicorn | 2.1.4 | Executes the RV32 firmware | A library, so a [recording](automation.md#recorded-runs) or the model answers every device access, and a run stops exactly at the first wrong one |
| QEMU | 10.2.1 | Runs the Linux guest | Its generic vhost-user device has a `vq_size` setting. The Linux driver needs it |
| Guest kernel | 6.8.0-163 from Ubuntu 24.04 | Stock `virtio_net` driver | The host interface rules marked L were observed on Linux 6.8 |
| Python | 3.14.4 | Test package | Distribution default |
| pytest, xdist, timeout | 9.0.2, 3.8.0, 2.4.0 | Guest tests | Fixtures match virtual machine lifetimes |
| Hypothesis | 6.151.5 | Self-tests of the Python mailbox client | Shrinks failing inputs |
| mypy, ruff | 1.19.1, 0.17.8 | Python types and lint | ruff is not in the archive. It is installed by hash |
| zizmor | 1.33.1 | Security lint of the workflows | Named by the [standards](standards.md). Not in the archive, installed by hash |
| gh-actions-lock | 0.5.1 | Writes and checks the actions lockfile | GitHub's own tool. Installed by hash |
| ansible-core, ansible-lint | 2.20.1, 26.1.1 | Own runner setup | Declarative, needs no agent |
| ShellCheck, SQLite | 0.11.0, 3.46.1 | Shell lint, results store | No server |

libFuzzer drives sequences of control commands, ring contents, mailbox requests
and vhost messages against the reference model. CBMC covers single commands up to
a bound, and the random host is not guided by coverage. Mull is a candidate for
stage 8. It is added by hash when a build for the pinned Clang passes a capability
test.

Not used: ThreadSanitizer, because the model and the adapter share one thread,
and it cannot see the guest process. gcovr and
lcov, because `llvm-cov` already reports line and branch coverage.

## Pinning

| Item | Pinned by |
| --- | --- |
| Base image | Digest |
| Project image | Hash of its inputs, which is its tag |
| Ubuntu packages | Exact version and snapshot date, `apt-get --snapshot` |
| Guest kernel package | Snapshot date and SHA-256 |
| ruff, zizmor, gh-actions-lock, ctcache | Version and hash |
| GitHub Actions | Commit, recorded in `.github/workflows/actions.lock` |

`tools/versions.toml` is the only list of versions that programs read. The table
above explains it, and the lint job fails if they differ.

GitHub recommends its
[lockfile](https://docs.github.com/en/actions/concepts/security/workflow-dependency-lockfiles)
over commits written in the workflow, because it also pins actions called by
other actions. CI workflows use only `checkout`, `cache`,
`upload-artifact` and `download-artifact`. The release workflow also uses
`attest`, and it builds without a cache.

### Update procedure

1. Change one tool in `tools/versions.toml` and the table. State the reason.
2. Build a new image. Never overwrite an old one.
3. Run all capability tests, then the complete change and nightly [tiers](automation.md#ci-tiers).
4. Compare with the old image: warnings, RV32 size, instruction counts, replay traces. Explain each difference.
5. For a guest kernel or QEMU update, check every rule marked L in the [host interface](spec/host-interface.md) again.
6. Merge the change as one commit. The workflow `image.yml` then publishes the new image.

Rollback reverts that commit. The registry of the repository keeps every image that
was on `main`, under its tag.
Updates are considered at the start of a stage or when a tool has a relevant
defect.

## Capability tests

`ci/run.sh capability` runs all of them. A missing tool or a wrong version
fails.

| ID | Tool | Must pass | Must be caught |
| --- | --- | --- | --- |
| CAP-01 | C compilers | A sample of the C23 subset, all three | Ignored `[[nodiscard]]` result, unmarked fall-through, enum value outside its type |
| CAP-02 | C++ compilers | A sample of each C++23 feature below, both | Out-of-range `std::span` index stops an optimized build |
| CAP-03 | RV32 build | Freestanding image linked at `0x80000000` | Stack frame above the limit |
| CAP-04 | Sanitizers | Clean program exits 0 | Heap overflow, and an array overflow inside one structure |
| CAP-05 | CBMC | Correct length check verified for all 32-bit counts | Same check with a 32-bit wrap, and a loop beyond its bound |
| CAP-06 | cppcheck, `-fanalyzer`, clang-tidy | C23 sample accepted | Out-of-bounds index, null dereference, returned stack address, one each |
| CAP-23 | ccache | The same command takes the object from the cache | A changed header, and a warning that is an error |
| CAP-22 | ctcache | A file that passed is not checked again | A `NOLINT` comment that is removed, in the file or in a header |
| CAP-07 | `llvm-cov` | Counts are not zero | A branch and an MC/DC condition known to be missed are reported missed |
| CAP-08 | CTest, GoogleTest | One passing test | Failing test, empty selection |
| CAP-09 | pytest, xdist, timeout | One passing test | Unknown marker, empty selection, killed worker, test over its limit |
| CAP-10 | QEMU | `vhost-user-test-device-pci` lists `vq_size`, `num_vqs`, `config_size`, `virtio-id` | Unknown property refused |
| CAP-11 | Unicorn | RV32IMC code reaches device callbacks and stops after exactly `n` instructions | Unmapped access gives an error |
| CAP-12 | Unicorn | Code that a device access rewrites executes after `uc_ctl_remove_cache` | The same without that call runs the old code |
| CAP-13 | Guest image | Boots, binds `virtio_net`, answers the agent | Image without the agent ends as ERROR at the boot deadline |
| CAP-14 | Hypothesis, mypy, ruff, ShellCheck, clang-format | Clean sample | One planted fault each |
| CAP-15 | Ansible | Second run of a sample role reports `changed=0` | An append task reports a change |
| CAP-17 | libFuzzer | Runs a harness for a fixed number of inputs | A planted fault behind a two-byte comparison |
| CAP-18 | zizmor | A minimal workflow | A pull request title expanded inside a script |
| CAP-19 | gh-actions-lock | The lockfile of this repository | An action version that is not in the lockfile |
| CAP-20 | `-fcallgraph-info=su` | Calls and frame sizes of a chain of three functions, equal to `-fstack-usage` | A call through a pointer has no known target |
| CAP-21 | Unicorn | `wfi` ends a run, and the next run continues behind it | The same code without `wfi` runs to its end |
| CAP-24 | Unicorn | The instructions of all blocks are the executed ones, counted one by one | A block that goes on behind `wfi`, where the run ends |
| CAP-25 | GDB | A breakpoint with a condition stops in the child process at the one call that meets it, and shows the arguments | A condition that no call meets lets the program run to its end |
| CAP-16 | SQLite | Valid row stored in a STRICT table | Text in an integer column refused |

Known limits, which these tests check again:

| Tool | Limit | Consequence |
| --- | --- | --- |
| GoogleTest | A filter that matches nothing and an unknown flag both exit 0 | CTest presets set `noTestsAction` to `error` |
| CTest, pytest | A run with only skipped tests exits 0 | The job runner counts executed tests, see [automation](automation.md#results) |
| AddressSanitizer | Silent on an overflow inside one structure | UBSan always runs with it |
| CBMC | C11 by default. In 6.6.0 its compiler wrapper `goto-cc` rejects C23 attributes | Run `cbmc --c23` on source files |
| ctcache | By default it does not notice a removed `NOLINT`. It never notices another clang-tidy | `tools/nict/tidy.py` turns on both settings for comments and `ci/run.sh` keeps one cache for each image |
| Unicorn | Accepts misaligned RAM access. Has no interrupt model | `-mstrict-align`. No claim about interrupts |
| Unicorn | `wfi` ends a run with the program counter behind it | The runner takes this as the wait of the loop and continues there |
| Unicorn | A call into Python for each instruction is slow | The runner counts whole blocks, up to a `wfi`. CAP-24 compares both |
| Unicorn | Stale code is executed only within one run. Every new run translates again | CAP-12 rewrites the code during a run |
| pytest | Version 9 ignores `--strict-markers` in `addopts` and only warns | `strict_markers = true` in `pyproject.toml` |

## Firmware language: C23

Only this subset is allowed beyond C17.

| Feature | Where | Why |
| --- | --- | --- |
| `<stdckdint.h>` | Host and mailbox lengths and counts | Overflow is a visible branch. Serves CTL-18 |
| `enum : uint8_t` | States and codes | Fixed size in records. Out-of-range constants do not compile |
| `enum : uint32_t` without a name | Integer constants, such as addresses and magics | Typed, unlike macros. C17 cannot hold `0xFFFFFFFF` here |
| `[[nodiscard]]` | Functions returning a status | An ignored error does not compile |
| `[[fallthrough]]` | Intended `switch` fall-through | Unmarked cases do not compile |
| `static_assert`, `bool` as keywords | Layout checks, flags | No headers needed |

| Not used | Reason |
| --- | --- |
| `constexpr` | CBMC 6.6 rejects it. Typed enums cover the need |
| `<stdbit.h>` | Absent from the bare-metal toolchain |
| `nullptr`, `typeof`, `auto`, `#embed`, `_BitInt` | No problem here needs them |
| Variable-length arrays | Unbounded stack |
| Bit-fields in wire or register layouts | Bit order is chosen by the compiler |
| Plain `char` as a number | Signed on x86-64, unsigned on RV32 |

The bare-metal package has no C library. Firmware supplies `memcpy`, `memmove`,
`memset` and `memcmp`, which GCC may call even in freestanding code.

## Model and host language: C++23

| Feature | Where | Why |
| --- | --- | --- |
| `std::expected` | Replay loading, vhost-user message parsing | The error reason stays with the result. No exception crosses C code |
| `std::span` | Frames, ring buffers, mailbox bytes | Pointer and length cannot separate |
| Designated initializers | Profiles, fault settings | Each value is named at its use |
| `std::println` | Check reports, tool output | Format errors do not compile |
| `std::to_underlying` | Register values and codes in reports | No cast to a guessed type |

| Not used | Reason |
| --- | --- |
| Concepts for runner or clock | The replay file selects the runner at run time, so a virtual interface fits |
| Modules, `import std` | Extra build setup without a need. CMake does not look for them, because its flags for modules keep ccache from working |
| `std::mdspan`, `std::stacktrace` | First is absent from libstdc++ 15. Second needs an extra library, and sanitizers print stacks |
| Coroutines, `std::generator`, `std::flat_map` | No problem here needs them |

## Test language: Python 3.14

| Feature | Where | Why |
| --- | --- | --- |
| `dataclass(frozen, slots, kw_only)` | Result, manifest, failure records | A record cannot change or gain a misspelled field |
| `StrEnum`, `match`, `assert_never` | Result states, failure kinds | mypy reports a missing case |
| `Protocol` | Guest and NIC process interfaces | Self-tests use fakes without inheritance |
| `pathlib`, `tomllib` | Paths, `tools/versions.toml` | Standard library, no extra package |

Not used: `asyncio` and free-threaded builds (one process per worker),
subinterpreters, template strings, `compression.zstd`.

## Compiler flags

| Flag | Build | Reason |
| --- | --- | --- |
| `-std=c23`, `-std=c++23` | All | No silent GNU extensions |
| `-Wall -Wextra -Werror` | All | A warning is a failure |
| `-Wconversion -Wshadow` | All | Lost bits, hidden names |
| `-Wsign-conversion -Wundef -Wvla -Wmissing-prototypes -Wswitch-enum -Wcast-align` | Firmware | Subset rules above, missing enum cases |
| `-Wimplicit-fallthrough` | Firmware | Unmarked cases do not compile. Clang does not include it in `-Wextra` |
| `-Wsuggest-override -Wnon-virtual-dtor` | C++ | Interface mistakes |
| `-ffreestanding` | Firmware | No hosted library assumed |
| `-march=rv32imc_zicsr -mabi=ilp32 -mstrict-align` | RV32 | Target CPU, no misaligned access |
| `-Os -ffunction-sections -Wl,--gc-sections` | RV32 | Small image |
| `-fstack-usage -Wstack-usage=256` | RV32 | Frame limit in bytes, initial choice |
| `-fcallgraph-info=su` | RV32 | Call graph with the frame size of each function, for the stack depth |
| `-nostdlib -lgcc -Wl,--fatal-warnings` | RV32 | Only compiler support code is linked |
| `-Wl,--build-id=sha1 -ffile-prefix-map` | RV32, native | Binary identity independent of the build path |
| `-fsanitize=address,undefined -fno-sanitize-recover=all` | Sanitizer | The first report fails the test |
| `-O1 -g1` | Sanitizer | The build takes a third less time than with `-O2`, the tests take as long, and a report still names function and line. `gcc` and `clang` run the same tests with `-O2` |
| `-static-libasan -static-libubsan` | Sanitizer | The same checks. Each call of a function with locals enters the runtime, and as a shared library it needs up to twice the time for that |
| `-fsanitize=fuzzer-no-link`, `-fsanitize=fuzzer` | Fuzz job, Clang | Coverage for libFuzzer in every object, its main function in `fuzz_commands` only |
| `-D_GLIBCXX_ASSERTIONS` | All test builds | Checks `span` and `expected` access in optimized code |
