"""The job `static`: the structure of the firmware, rows W-FWK-01 to W-FWK-04, two
analyzers, the adopted rules of docs/standards.md and the compiler flags. It reads
the source and the objects of the preset `gcc`."""

import json
import re
import shlex
import subprocess
from collections import defaultdict
from collections.abc import Callable, Iterable, Iterator, Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path

from nict import syntax_tree, tables
from nict.results import InfrastructureError, Result, State
from nict.syntax_tree import Unit

PRESET = "gcc"
SOURCES = "firmware"
# Code for the RV32 build only, and tests of the authors.
OTHER_SOURCES = ("firmware/rv32", "firmware/boot", "firmware/tests")

DEVICE_FUNCTIONS = frozenset({"device_read32", "device_write32"})
ALLOWED_UNDEFINED = DEVICE_FUNCTIONS | {"memcpy", "memmove", "memset", "memcmp"}
STACK_ALLOCATORS = re.compile(r"(__builtin_)?alloca(_with_align.*)?$")
# The functions that a call through a pointer can reach, for the function that has
# the call. Without an entry such a call is an error (FWK-03).
INDIRECT_TARGETS: Mapping[str, frozenset[str]] = {}

# docs/spec/device-interface.md, Address map. The offsets are not addresses.
DEVICE_ADDRESSES = range(0x40000000, 0x40032000)
BASE_CONSTANTS = frozenset({"REGISTER_BASE", "RETAINED_BASE", "SETTINGS_BASE", "COMMAND_BASE"})

ANALYZER = ("-O1", "-fanalyzer", "-Werror", "-o", "/dev/null")
CPPCHECK = (
    "cppcheck",
    "--std=c23",
    "--enable=warning,portability",
    "--inline-suppr",
    "--error-exitcode=1",
    "--quiet",
)

CPPCHECK_RULES = (
    "cppcheck",
    "--std=c23",
    "--addon=misra",
    "--enable=style,warning",
    "--inline-suppr",
    "--quiet",
    "--template={file}:{line} {id}",
)


@dataclass(frozen=True, slots=True, kw_only=True)
class Source:
    path: str
    object: Path
    options: tuple[str, ...]
    unit: Unit

    @property
    def module(self) -> str:
        return module_of(self.path)


def module_of(path: str) -> str:
    return Path(path).stem


def firmware_sources(root: Path) -> list[Source]:
    """What the build compiles from firmware/, with its own options."""
    build = root / "build" / PRESET
    commands = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    sources = []
    for entry in commands:
        path = Path(entry["file"]).resolve()
        if not path.is_relative_to(root.resolve() / SOURCES):
            continue
        name = str(path.relative_to(root.resolve()))
        if name.startswith(OTHER_SOURCES):
            continue
        arguments = shlex.split(entry["command"])
        options = tuple(_preprocessor_options(arguments[1:]))
        sources.append(
            Source(
                path=name,
                object=Path(entry["directory"]) / entry["output"],
                options=options,
                unit=syntax_tree.parse(path, options, root),
            )
        )
    if not sources:
        raise InfrastructureError(f"the build compiles nothing from {SOURCES}/")
    return sources


def _preprocessor_options(arguments: Sequence[str]) -> Iterator[str]:
    """The options that change the meaning of the source."""
    following = False
    for argument in arguments:
        if following or argument.startswith(("-I", "-D", "-U", "-std=", "-ffreestanding")):
            yield argument
            following = argument in ("-I", "-D", "-U")
        elif argument in ("-isystem", "-iquote", "-include"):
            yield argument
            following = True


# W-FWK-01


def writable_objects(sources: Iterable[Source]) -> Iterator[tuple[str, str, bool]]:
    """Object file, symbol and whether it has a start value, for everything that
    the program can change."""
    for source in sources:
        listing = _readelf("-SsW", source.object)
        writable = {
            match["index"]: match["name"]
            for match in re.finditer(
                r"^\s*\[\s*(?P<index>\d+)\]\s+(?P<name>\S+)\s+\S+\s+[0-9a-f]+\s+[0-9a-f]+\s+"
                r"(?P<size>[0-9a-f]+)\s+\S+\s+(?P<flags>[A-Za-z]*)\s",
                listing,
                re.MULTILINE,
            )
            # The linker makes .data.rel.ro read-only: constant tables of addresses.
            if {"W", "A"} <= set(match["flags"])
            and int(match["size"], 16) > 0
            and not match["name"].startswith(".data.rel.ro")
        }
        named = set()
        for kind, index, symbol in re.findall(
            r"^\s*\d+:\s+[0-9a-f]+\s+\S+\s+(OBJECT|TLS|COMMON)\s+\S+\s+\S+\s+(\S+)\s+(\S+)$",
            listing,
            re.MULTILINE,
        ):
            if index in writable or index == "COM" or kind == "COMMON":
                named.add(index)
                section = writable.get(index, ".bss")
                yield source.path, symbol, not section.startswith((".bss", ".tbss"))
        for index, section in writable.items():
            if index not in named:
                yield source.path, f"unnamed data in {section}", not section.startswith(".bss")


def state_problems(sources: Sequence[Source]) -> Iterator[str]:
    found = list(writable_objects(sources))
    names = [f"{symbol} in {path}" for path, symbol, _ in found]
    if len(found) != 1:
        yield f"{len(found)} writable objects instead of one: {', '.join(names) or 'none'}"
    for path, symbol, initialized in found:
        if initialized:
            yield f"{path}: {symbol} has a start value, so it is in .data"
    # The compiler removes a variable that is only written, so the source counts too.
    declared = {
        str(variable.place): variable.what
        for source in sources
        for variable in source.unit.variables
        if variable.place.file.startswith(SOURCES)
    }
    if len(declared) > 1:
        places = ", ".join(f"{name} at {place}" for place, name in sorted(declared.items()))
        yield f"{len(declared)} variables that outlive a call: {places}"


# W-FWK-02


def accessing_functions(sources: Sequence[Source]) -> set[str]:
    """The functions of `hal` that access the device, directly or not."""
    calls = defaultdict(set)
    for source in sources:
        if source.module == "hal":
            for call in source.unit.calls:
                calls[call.caller].add(call.callee)
    found = set(DEVICE_FUNCTIONS)
    while more := {name for name, callees in calls.items() if callees & found} - found:
        found |= more
    return found


def access_problems(sources: Sequence[Source]) -> Iterator[str]:
    accessing = accessing_functions(sources)
    if accessing == DEVICE_FUNCTIONS:
        yield "no function of hal accesses the device"
    problems = set()
    for source in sources:
        for place, calls in source.unit.statements:
            here = [call for call in calls if call in accessing]
            if len(here) > 1 and place.file.startswith(SOURCES):
                problems.add(f"{place}: one statement calls {' and '.join(here)}")
        for call in source.unit.calls:
            outside = module_of(call.place.file) != "hal"
            if call.callee in DEVICE_FUNCTIONS and outside:
                problems.add(f"{call.place}: {call.callee} is called outside hal")
        for place, number in source.unit.numbers:
            if number in DEVICE_ADDRESSES and _is_other_module(place.file):
                problems.add(f"{place}: the device address {number:#x} outside hal")
        for constant in source.unit.constants:
            if constant.what in BASE_CONSTANTS and _is_other_module(constant.place.file):
                problems.add(f"{constant.place}: {constant.what} outside hal")
    yield from sorted(problems)


def _is_other_module(file: str) -> bool:
    return file.startswith(SOURCES) and module_of(file) != "hal"


# W-FWK-03


def call_problems(
    sources: Sequence[Source],
    indirect_targets: Mapping[str, frozenset[str]] = INDIRECT_TARGETS,
) -> Iterator[str]:
    edges: defaultdict[str, set[str]] = defaultdict(set)
    problems = set()
    for source in sources:
        for call in source.unit.calls:
            if call.callee:
                edges[call.caller].add(call.callee)
                if STACK_ALLOCATORS.match(call.callee):
                    problems.add(f"{call.place}: {call.callee} allocates memory")
            elif call.caller in indirect_targets:
                edges[call.caller] |= indirect_targets[call.caller]
            else:
                problems.add(
                    f"{call.place}: indirect call in {call.caller} without a listed target set"
                )
    problems |= {f"cycle of {' and '.join(sorted(c))}" for c in syntax_tree.cycles(edges)}
    yield from sorted(problems)
    yield from undefined_problems(sources)


def undefined_problems(sources: Sequence[Source]) -> Iterator[str]:
    wanted: dict[str, str] = {}
    defined = set()
    for source in sources:
        for index, symbol in re.findall(
            r"^\s*\d+:\s+[0-9a-f]+\s+\S+\s+\S+\s+(?:GLOBAL|WEAK)\s+\S+\s+(\S+)\s+(\S+)$",
            _readelf("-sW", source.object),
            re.MULTILINE,
        ):
            if index == "UND":
                wanted.setdefault(symbol, source.path)
            else:
                defined.add(symbol)
    for symbol, path in sorted(wanted.items()):
        # The linker defines this one for code that can be loaded anywhere.
        if symbol not in defined | ALLOWED_UNDEFINED | {"_GLOBAL_OFFSET_TABLE_"}:
            yield f"{path}: undefined symbol {symbol}"


# W-FWK-04


def module_order(specification: str) -> list[str]:
    """The module table. A module may use those above it."""
    rows = tables.markdown_rows(specification, ("Module", "Owns"))
    order = [row[0].strip("`") for row in rows]
    if not order:
        raise InfrastructureError("the specification has no table with the columns Module, Owns")
    return order


def order_problems(sources: Sequence[Source], order: Sequence[str], root: Path) -> Iterator[str]:
    place_in_table = {module: index for index, module in enumerate(order)}
    files = _files_of(sources, root)
    for file in files:
        if module_of(file) not in place_in_table:
            yield f"{file}: no module of this name in the specification"

    def is_wrong(user: str, used: str) -> bool:
        last = len(order)
        return place_in_table.get(used, last) > place_in_table.get(user, last)

    for file in files:
        text = (root / file).read_text(encoding="utf-8")
        for number, line in enumerate(text.splitlines(), start=1):
            included = re.match(r'\s*#\s*include\s*"([^"]+)"', line)
            if not included or included[1].startswith("interface/"):
                continue
            module = module_of(included[1])
            if module not in place_in_table:
                yield f"{file}:{number}: includes {included[1]}, which is no module"
            elif is_wrong(module_of(file), module):
                yield f"{file}:{number}: {module_of(file)} includes {module}, which is below it"
    home = {
        function.name: module_of(function.place.file)
        for source in sources
        for function in source.unit.functions
        if function.place.file.startswith(SOURCES)
    }
    problems = set()
    for source in sources:
        for call in source.unit.calls:
            user, used = module_of(call.place.file), home.get(call.callee)
            if used and is_wrong(user, used):
                problems.add(f"{call.place}: {user} calls {call.callee} of {used}, below it")
    yield from sorted(problems)


def _files_of(sources: Sequence[Source], root: Path) -> list[str]:
    """The sources and every header beside them."""
    headers = {
        str(path.relative_to(root))
        for source in sources
        for path in (root / source.path).parent.glob("*.h")
    }
    return sorted({source.path for source in sources} | headers)


# The analyzers and the adopted rules


def adopted_checks(standards: str, tool: str) -> list[str]:
    """The checks of a tool in the list of adopted rules."""
    listed = tables.markdown_rows(standards, ("Rule", "MISRA C", "CERT C", "Checked by"))
    checks = [row[3].removeprefix(f"{tool} ") for row in listed if row[3].startswith(f"{tool} ")]
    if not checks:
        raise InfrastructureError(f"docs/standards.md lists no check of {tool}")
    return [check.strip("`") for check in checks]


def adopted_rule_problems(
    sources: Sequence[Source], adopted: Sequence[str], root: Path
) -> Iterator[str]:
    """What cppcheck finds against the adopted rules. It reports others as well."""
    for source in sources:
        options = [option for option in source.options if option.startswith(("-I", "-D", "-U"))]
        done = subprocess.run(
            [*CPPCHECK_RULES, *options, source.path],
            cwd=root,
            capture_output=True,
            text=True,
            check=False,
        )
        if done.returncode != 0:
            raise InfrastructureError(f"cppcheck cannot read {source.path}: {done.stderr}")
        for line in (done.stdout + done.stderr).splitlines():
            place, _, check = line.rpartition(" ")
            if check in adopted:
                yield f"{place}: {check}"


def firmware_flags(toolchain: str) -> list[str]:
    flags = [
        flag
        for cell, build, *_ in tables.markdown_rows(toolchain, ("Flag", "Build", "Reason"))
        if build in ("All", "Firmware")
        for flag in re.findall(r"-[^\s,`]+", cell)
        if "c++" not in flag
    ]
    if not flags:
        raise InfrastructureError("docs/toolchain.md lists no flags of the firmware")
    return flags


def flag_problems(root: Path, toolchain: str) -> Iterator[str]:
    """The compiler enforces rules only with the flags that docs/toolchain.md lists."""
    wanted = firmware_flags(toolchain)
    commands = json.loads((root / "build" / PRESET / "compile_commands.json").read_text("utf-8"))
    for entry in commands:
        path = Path(entry["file"]).resolve()
        if not path.is_relative_to(root.resolve() / SOURCES):
            continue
        name = str(path.relative_to(root.resolve()))
        if name.startswith(OTHER_SOURCES):
            continue
        # CMake writes the older name of C23.
        given = ["-std=c23" if f == "-std=c2x" else f for f in shlex.split(entry["command"])]
        if off := [flag for flag in given if flag.startswith("-Wno-") or flag == "-w"]:
            yield f"{name}: compiled with {off[0]}"
        if missing := [flag for flag in wanted if flag not in given]:
            yield f"{name}: compiled without {' '.join(missing)}"


def analyzer_problems(sources: Sequence[Source], root: Path) -> Iterator[str]:
    for source in sources:
        command = ["gcc-15", *source.options, *ANALYZER, "-c", source.path]
        yield from _output_of(command, root)


def cppcheck_problems(sources: Sequence[Source], root: Path) -> Iterator[str]:
    for source in sources:
        options = [option for option in source.options if option.startswith(("-I", "-D", "-U"))]
        yield from _output_of([*CPPCHECK, *options, source.path], root)


def _output_of(command: Sequence[str], root: Path) -> Iterator[str]:
    done = subprocess.run(command, cwd=root, capture_output=True, text=True, check=False)
    if done.returncode != 0:
        yield (done.stdout + done.stderr).strip() or f"{command[0]}: exit code {done.returncode}"


def _readelf(options: str, file: Path) -> str:
    done = subprocess.run(["readelf", options, file], capture_output=True, text=True, check=False)
    if done.returncode != 0:
        raise InfrastructureError(f"readelf cannot read {file}: {done.stderr.strip()}")
    return done.stdout


def build(root: Path) -> None:
    """Builds the library `firmware`. Raises if there is none."""
    configure = ["cmake", "--preset", PRESET]
    if subprocess.run(configure, cwd=root, check=False).returncode != 0:
        raise InfrastructureError(f"cannot configure the preset {PRESET}")
    listing = subprocess.run(
        ["cmake", "--build", "--preset", PRESET, "--target", "help"],
        cwd=root,
        capture_output=True,
        text=True,
        check=True,
    )
    if not re.search(r"^firmware:", listing.stdout, re.MULTILINE):
        raise InfrastructureError("NOT_RUN: there is no CMake library firmware")
    compile_it = ["cmake", "--build", "--preset", PRESET, "--target", "firmware"]
    if subprocess.run(compile_it, cwd=root, check=False).returncode != 0:
        raise InfrastructureError("the library firmware does not build")


def run_static(selection: Sequence[str], root: Path = Path()) -> list[Result]:
    checks: dict[str, Callable[[], Iterator[str]]] = {
        "W-FWK-01": lambda: state_problems(sources),
        "W-FWK-02": lambda: access_problems(sources),
        "W-FWK-03": lambda: call_problems(sources),
        "W-FWK-04": lambda: order_problems(sources, order, root),
        "cppcheck": lambda: cppcheck_problems(sources, root),
        "gcc -fanalyzer": lambda: analyzer_problems(sources, root),
        "adopted rules": lambda: adopted_rule_problems(sources, adopted, root),
        "flags": lambda: flag_problems(root, toolchain),
    }
    if unknown := set(selection) - set(checks):
        return [Result(test=n, state=State.ERROR, reason="no such check") for n in sorted(unknown)]
    wanted = selection or list(checks)
    try:
        build(root)
        sources = firmware_sources(root)
        adopted = adopted_checks((root / "docs/standards.md").read_text("utf-8"), "cppcheck")
        toolchain = (root / "docs/toolchain.md").read_text("utf-8")
        order = module_order((root / "docs/spec/firmware.md").read_text(encoding="utf-8"))
    except (InfrastructureError, OSError) as error:
        return [Result(test=name, state=State.ERROR, reason=str(error)) for name in wanted]
    results = []
    for name in wanted:
        problems = list(checks[name]())
        for problem in problems:
            print(f"{name}: {problem}")
        state = State.FAIL if problems else State.PASS
        results.append(Result(test=name, state=state, reason=problems[0] if problems else ""))
    return results
