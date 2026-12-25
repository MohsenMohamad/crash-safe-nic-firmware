"""CAP-01 to CAP-04, CAP-07, CAP-17 and CAP-20."""

import json
import re

import pytest

C_WARNINGS = [
    "-std=c23",
    *("-Wall", "-Wextra", "-Werror", "-Wconversion", "-Wshadow", "-Wsign-conversion", "-Wundef"),
    *("-Wvla", "-Wmissing-prototypes", "-Wswitch-enum", "-Wcast-align", "-Wimplicit-fallthrough"),
]
RV32 = ["-ffreestanding", "-march=rv32imc_zicsr", "-mabi=ilp32", "-mstrict-align", "-Os"]
C_COMPILERS = {
    "gcc": ["gcc-15", *C_WARNINGS],
    "clang": ["clang-21", *C_WARNINGS],
    "rv32": ["riscv64-unknown-elf-gcc", *C_WARNINGS, *RV32],
}

C23_SAMPLE = """\
#include <stdckdint.h>
#include <stdint.h>

enum state : uint8_t { STATE_IDLE = 0, STATE_LAST = 255 };
enum : uint32_t { MAGIC = 0xFFFFFFFF };
static_assert(sizeof(enum state) == 1);

[[nodiscard]] static bool add(uint32_t a, uint32_t b, uint32_t *sum) {
    return !ckd_add(sum, a, b);
}

uint32_t sample(uint32_t kind);
uint32_t sample(uint32_t kind) {
    uint32_t sum = 0;
    if (!add(kind, MAGIC, &sum)) {
        return 0;
    }
    switch (kind) {
        case 0:
            sum += 1;
            [[fallthrough]];
        case 1:
            sum += 2;
            break;
        default:
            break;
    }
    return sum;
}
"""


def errors_of(output: str) -> list[str]:
    return re.findall(r"error: (.*)", output)


@pytest.mark.parametrize("compiler", C_COMPILERS)
def test_cap_01_c23_subset_is_accepted(tool, tmp_path, compiler):
    (tmp_path / "sample.c").write_text(C23_SAMPLE)
    done = tool(*C_COMPILERS[compiler], "-c", "sample.c", "-o", "sample.o")
    assert (done.returncode, done.stdout) == (0, "")


@pytest.mark.parametrize("compiler", C_COMPILERS)
@pytest.mark.parametrize(
    "fault",
    [
        ("if (!add(kind, MAGIC, &sum)) {", "add(kind, 1, &sum); if (sum == 7) {", "nodiscard"),
        ("            [[fallthrough]];\n", "", "fall.*through"),
        ("STATE_LAST = 255", "STATE_LAST = 256", "256|outside the range|not representable"),
    ],
    ids=["ignored-result", "unmarked-fall-through", "enum-value-outside-type"],
)
def test_cap_01_subset_violation_is_caught(tool, tmp_path, compiler, fault):
    clean, planted, reason = fault
    assert C23_SAMPLE.count(clean) == 1
    (tmp_path / "sample.c").write_text(C23_SAMPLE.replace(clean, planted))
    done = tool(*C_COMPILERS[compiler], "-c", "sample.c", "-o", "sample.o")
    assert done.returncode == 1
    errors = errors_of(done.stdout)
    assert len(errors) == 1, done.stdout
    assert re.search(reason, errors[0]), done.stdout


CXX_FLAGS = "-std=c++23 -Wall -Wextra -Werror -Wconversion -Wshadow -O2 -D_GLIBCXX_ASSERTIONS"
CXX_SAMPLE = """\
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <print>
#include <span>
#include <string>
#include <utility>
#include <vector>

enum class Code : std::uint8_t { bad = 7 };
struct Profile { int pairs = 0; int entries = 0; };

static std::expected<int, Code> parse(std::span<const int> values, std::size_t index) {
    if (values.empty()) { return std::unexpected(Code::bad); }
    return values[index];
}

int main(int argc, char** argv) {
    const std::vector<int> values(4, 5);
    const Profile profile{.pairs = 4, .entries = 16};
    const auto index = static_cast<std::size_t>(std::atoi(argc > 1 ? argv[1] : "0"));
    std::println("{} {} {}", parse(values, index).value(), profile.pairs + profile.entries,
                 std::to_underlying(parse({}, 0).error()));
}
"""


@pytest.mark.parametrize("compiler", ["g++-15", "clang++-21"])
def test_cap_02_cxx23_features_and_checked_span(tool, tmp_path, compiler):
    (tmp_path / "sample.cpp").write_text(CXX_SAMPLE)
    built = tool(compiler, *CXX_FLAGS.split(), "sample.cpp", "-o", "sample")
    assert (built.returncode, built.stdout) == (0, "")

    last = tool("./sample", "3")
    assert (last.returncode, last.stdout) == (0, "5 20 7\n")

    outside = tool("./sample", "4")
    assert outside.returncode == -6
    assert re.search(r"span.*Assertion '__idx < size\(\)' failed", outside.stdout), outside.stdout


LINKER_SCRIPT = """\
ENTRY(_start)
SECTIONS { . = 0x80000000; .text : { *(.text.start) *(.text*) *(.rodata*) } .bss : { *(.bss*) } }
"""
RV32_SAMPLE = """\
#include <stdint.h>
[[noreturn]] void _start(void);
[[gnu::section(".text.start")]] void _start(void) {
    volatile uint8_t frame[FRAME];
    frame[0] = 1;
    for (;;) { frame[1] = frame[0]; }
}
"""


def test_cap_03_rv32_image_and_stack_limit(tool, tmp_path):
    (tmp_path / "image.ld").write_text(LINKER_SCRIPT)
    (tmp_path / "image.c").write_text(RV32_SAMPLE)
    build = [*C_COMPILERS["rv32"], "-Wstack-usage=256", "-nostdlib", "-Wl,--fatal-warnings"]
    build += ["-T", "image.ld", "image.c", "-lgcc", "-o", "image.elf"]

    done = tool(*build, "-DFRAME=128")
    assert (done.returncode, done.stdout) == (0, "")
    header = tool("riscv64-unknown-elf-readelf", "--file-header", "--program-headers", "image.elf")
    assert re.search(r"Class:\s+ELF32", header.stdout)
    assert re.search(r"Entry point address:\s+0x80000000", header.stdout)
    assert re.search(r"LOAD\s+\S+\s+0x80000000\s+0x80000000", header.stdout)

    done = tool(*build, "-DFRAME=512")
    assert done.returncode != 0
    errors = errors_of(done.stdout)
    assert len(errors) == 1, done.stdout
    assert "stack usage is" in errors[0]


CALL_GRAPH_SAMPLE = """\
#include <stdint.h>
[[gnu::noinline]] static uint32_t leaf(uint32_t value) {
    volatile uint32_t frame[32] = {value};
    return frame[value & 31U];
}
[[gnu::noinline]] static uint32_t middle(uint32_t value) {
    volatile uint32_t frame[8] = {value};
    return leaf(frame[value & 7U]) + frame[0];
}
uint32_t entry(uint32_t value);
uint32_t entry(uint32_t value) {
#ifdef INDIRECT
    uint32_t (*volatile call)(uint32_t) = middle;
    return call(value) + 1U;
#else
    return middle(value) + 1U;
#endif
}
"""


@pytest.mark.parametrize("fault", [(), ("-DINDIRECT",)])
def test_cap_20_call_graph_with_frame_sizes(tool, tmp_path, fault):
    """The deepest stack of a program is the sum along the longest path."""
    (tmp_path / "graph.c").write_text(CALL_GRAPH_SAMPLE)
    flags = ["-Os", "-fstack-usage", "-fcallgraph-info=su", "-c", "graph.c", "-o", "graph.o"]
    done = tool(*C_COMPILERS["rv32"], *flags, *fault)
    assert (done.returncode, done.stdout) == (0, "")
    graph = (tmp_path / "graph.ci").read_text()
    frames = {
        title.rpartition(":")[2]: int(size)
        for title, size in re.findall(r'node: \{ title: "([^"]+)".*?(\d+) bytes \(static\)', graph)
    }
    usage = (tmp_path / "graph.su").read_text()
    assert frames == {
        line.split("\t")[0].rpartition(":")[2]: int(line.split("\t")[1])
        for line in usage.splitlines()
    }
    # An array of 128 bytes is in the frame of `leaf`, and one of 32 in `middle`.
    assert set(frames) == {"leaf", "middle", "entry"}
    assert 128 <= frames["leaf"] < 256
    assert 32 <= frames["middle"] < 128
    calls = {
        (source.rpartition(":")[2], target.rpartition(":")[2])
        for source, target in re.findall(
            r'edge: \{ sourcename: "([^"]+)" targetname: "([^"]+)"', graph
        )
    }
    # A call through a pointer has no target, so a sum along the paths needs to refuse it.
    first = ("entry", "__indirect_call" if fault else "middle")
    # The compiler clears both arrays with a function that no source line calls.
    assert calls == {first, ("middle", "leaf"), ("middle", "memset"), ("leaf", "memset")}


SANITIZER_SAMPLE = """\
#include <stdlib.h>
struct table { int mac[4]; int after; };
int main(int argc, char **argv) {
    volatile int index = atoi(argv[2]);
    int result = 0;
    if (argc == 3 && argv[1][0] == 'h') {
        int *heap = calloc(4, sizeof(int));
        result = heap[index];
        free(heap);
    } else {
        struct table table = {0};
        result = table.mac[index];
    }
    return result;
}
"""


@pytest.mark.parametrize("compiler", ["gcc-15", "clang-21"])
def test_cap_04_sanitizers(tool, tmp_path, compiler):
    (tmp_path / "sample.c").write_text(SANITIZER_SAMPLE)
    flags = ["-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    built = tool(compiler, *flags, "sample.c", "-o", "sample")
    assert (built.returncode, built.stdout) == (0, "")

    for place in ("heap", "table"):
        clean = tool("./sample", place, "3")
        assert (clean.returncode, clean.stdout) == (0, "")

    heap = tool("./sample", "heap", "4")
    assert heap.returncode != 0
    assert "AddressSanitizer: heap-buffer-overflow" in heap.stdout

    # AddressSanitizer alone is silent here, because the read stays in the structure.
    table = tool("./sample", "table", "4")
    assert table.returncode != 0
    assert "index 4 out of bounds for type 'int[4]'" in table.stdout.replace("int [4]", "int[4]")
    assert "AddressSanitizer" not in table.stdout


COVERAGE_SAMPLE = """\
#include <stdlib.h>
static int both(int a, int b) {
    if (a && b) { return 1; }
    return 0;
}
int main(int argc, char **argv) {
    for (int i = 1; i + 1 < argc; i += 2) { (void)both(atoi(argv[i]), atoi(argv[i + 1])); }
    return 0;
}
"""


def test_cap_07_coverage_counts(tool, tmp_path):
    (tmp_path / "sample.c").write_text(COVERAGE_SAMPLE)
    flags = ["-fprofile-instr-generate", "-fcoverage-mapping", "-fcoverage-mcdc"]
    built = tool("clang-21", *flags, "sample.c", "-o", "sample")
    assert (built.returncode, built.stdout) == (0, "")

    def coverage_of_both(*arguments: str) -> tuple[int, dict[str, tuple[int, int]]]:
        env = {"LLVM_PROFILE_FILE": str(tmp_path / "raw")}
        assert tool("./sample", *arguments, env=env).returncode == 0
        merged = tool("llvm-profdata-21", "merge", "-sparse", "raw", "-o", "merged")
        assert merged.returncode == 0
        report = tool("llvm-cov-21", "export", "./sample", "-instr-profile=merged")
        functions = json.loads(report.stdout)["data"][0]["functions"]
        both = next(f for f in functions if f["name"].endswith("both"))
        taken = [side > 0 for branch in both["branches"] for side in branch[4:6]]
        conditions = [shown for record in both["mcdc_records"] for shown in record[-1]]
        return both["count"], {
            "branches": (sum(taken), len(taken)),
            "conditions": (sum(conditions), len(conditions)),
        }

    count, full = coverage_of_both("1", "1", "0", "1", "1", "0")
    assert count == 3
    assert full == {"branches": (4, 4), "conditions": (2, 2)}

    # Without the pair 1, 0 the condition b is never false.
    count, partial = coverage_of_both("1", "1", "0", "1")
    assert count == 2
    assert partial == {"branches": (3, 4), "conditions": (1, 2)}


FUZZ_SAMPLE = """\
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size >= 2 && data[0] == 0xA5 && data[1] == 0x3C) { FAULT; }
    return 0;
}
"""


def test_cap_17_libfuzzer(tool, tmp_path):
    (tmp_path / "harness.c").write_text(FUZZ_SAMPLE)
    build = ["clang-21", "-O1", "-fsanitize=fuzzer", "harness.c", "-o", "harness"]
    run = ["./harness", "-seed=1", "-max_len=8", "-runs=200000"]

    assert tool(*build, "-DFAULT=(void)0").returncode == 0
    clean = tool(*run)
    assert clean.returncode == 0
    assert "Done 200000 runs" in clean.stdout

    assert tool(*build, "-DFAULT=abort()").returncode == 0
    planted = tool(*run)
    assert planted.returncode != 0
    assert "deadly signal" in planted.stdout
    crash = next(tmp_path.glob("crash-*")).read_bytes()
    assert crash[:2] == b"\xa5\x3c"
