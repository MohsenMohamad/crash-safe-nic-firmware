"""Reads what the structure rules need from the syntax tree of Clang."""

import json
import re
import subprocess
from collections.abc import Iterator, Mapping, Sequence
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from nict.results import InfrastructureError

type Node = dict[str, Any]


@dataclass(frozen=True, slots=True)
class Place:
    file: str
    line: int

    def __str__(self) -> str:
        return f"{self.file}:{self.line}"


@dataclass(frozen=True, slots=True, kw_only=True)
class Function:
    """`name` is unique: a static function has its file in front."""

    name: str
    place: Place


@dataclass(frozen=True, slots=True, kw_only=True)
class Call:
    caller: str
    callee: str  # empty for a call through a pointer
    place: Place


@dataclass(frozen=True, slots=True, kw_only=True)
class Mention:
    """A number, a constant or a variable, with the place where the code names it."""

    what: str
    place: Place


@dataclass(slots=True)
class Unit:
    """One translation unit, headers included."""

    functions: list[Function] = field(default_factory=list)
    calls: list[Call] = field(default_factory=list)
    statements: list[tuple[Place, list[str]]] = field(default_factory=list)
    numbers: list[tuple[Place, int]] = field(default_factory=list)
    constants: list[Mention] = field(default_factory=list)
    variables: list[Mention] = field(default_factory=list)


def parse(source: Path, options: Sequence[str], root: Path) -> Unit:
    command = ["clang-21", *options, "-fsyntax-only", "-Xclang", "-ast-dump=json", str(source)]
    done = subprocess.run(command, cwd=root, capture_output=True, text=True, check=False)
    if done.returncode != 0:
        raise InfrastructureError(f"clang cannot parse {source}:\n{done.stderr.strip()}")
    return read_tree(json.loads(done.stdout), root)


def read_tree(tree: Node, root: Path) -> Unit:
    reader = _Reader(root)
    reader.visit(tree, statement=None)
    return reader.unit


def is_constant(declared: str) -> bool:
    """Whether an object of this C type is read-only as a whole."""
    if function_pointers := re.search(r"\(\*\s*(const)?", declared):
        return function_pointers[1] == "const"
    element = re.sub(r"(\s*\[[^\]]*\])+$", "", declared).strip()
    if element.endswith("*"):
        return False
    if "*" in element:
        return element.split("*")[-1].split() == ["const"]
    return "const" in element.split()


def _type_of(node: Node) -> str:
    declared = node["type"]
    return str(declared.get("desugaredQualType", declared["qualType"]))


class _Reader:
    """Clang names a file or a line only when it changes. So the walk follows the
    order of the output."""

    def __init__(self, root: Path) -> None:
        self.unit = Unit()
        self._root = root.resolve()
        self._file = ""
        self._line = 0
        self._function = ""
        self._names: dict[str, str] = {}

    def visit(self, node: Node, statement: list[str] | None) -> None:
        """`statement` collects the calls of the statement that is open."""
        place: Place | None = None
        for key in ("loc", "range"):
            if key in node:
                place = self._move(node[key], place)
        place = place or Place(self._file, self._line)
        kind = node.get("kind", "")
        outer = self._function
        # The outermost expression is a full expression. All parts of one
        # declaration count as one statement.
        opened: list[str] | None = None
        if statement is None and ("valueCategory" in node or kind == "DeclStmt"):
            statement = opened = []
        if kind == "FunctionDecl":
            self._declare(node, place)
        elif kind == "VarDecl":
            self._variable(node, place)
        elif statement is not None:
            self._expression(node, place, statement)
        for child in node.get("inner", []):
            if child:
                self.visit(child, statement)
        if opened:
            self.unit.statements.append((place, opened))
        self._function = outer

    def _expression(self, node: Node, place: Place, statement: list[str]) -> None:
        match node.get("kind"):
            case "IntegerLiteral":
                self.unit.numbers.append((place, int(node["value"])))
            case "DeclRefExpr":
                target = node.get("referencedDecl", {})
                if target.get("kind") == "EnumConstantDecl":
                    self.unit.constants.append(Mention(what=target["name"], place=place))
            case "CallExpr":
                callee = self._callee(node)
                self.unit.calls.append(Call(caller=self._function, callee=callee, place=place))
                statement.append(callee)

    def _move(self, location: Node, place: Place | None) -> Place | None:
        """Follows a location, and returns the first place that it names."""
        for key, value in location.items():
            if key == "file":
                self._file = self._relative(value)
            elif key == "line":
                self._line = value
            elif isinstance(value, dict) and key != "includedFrom":
                # The place of a macro use counts, not that of its definition.
                inner = self._move(value, None)
                if key in ("begin", "expansionLoc") and inner:
                    place = place or inner
        if "offset" in location and place is None:
            place = Place(self._file, self._line)
        return place

    def _relative(self, name: str) -> str:
        path = Path(name) if Path(name).is_absolute() else self._root / name
        path = path.resolve()
        return str(path.relative_to(self._root)) if path.is_relative_to(self._root) else name

    def _declare(self, node: Node, place: Place) -> None:
        name = node.get("name", "")
        if node.get("storageClass") == "static":
            name = f"{place.file}:{name}"
        self._names[node["id"]] = name
        if any(child.get("kind") == "CompoundStmt" for child in node.get("inner", [])):
            self._function = name
            self.unit.functions.append(Function(name=name, place=place))

    def _variable(self, node: Node, place: Place) -> None:
        """Remembers what lives as long as the program and can change."""
        storage = node.get("storageClass", "")
        lasting = storage == "static" or "tls" in node or (not self._function and not storage)
        if lasting and not node.get("constexpr") and not is_constant(_type_of(node)):
            self.unit.variables.append(Mention(what=node.get("name", ""), place=place))

    def _callee(self, call: Node) -> str:
        """The function that a call names, also in parentheses."""
        target = call["inner"][0]
        while target.get("kind") in ("ImplicitCastExpr", "ParenExpr"):
            target = target["inner"][0]
        declared = target.get("referencedDecl", {})
        if declared.get("kind") != "FunctionDecl":
            return ""
        return self._names.get(declared["id"], str(declared["name"]))


def cycles(edges: Mapping[str, set[str]]) -> Iterator[list[str]]:
    """Each group of functions that can reach themselves (Tarjan)."""
    index: dict[str, int] = {}
    low: dict[str, int] = {}
    stack: list[str] = []

    def connect(node: str) -> Iterator[list[str]]:
        index[node] = low[node] = len(index)
        stack.append(node)
        for target in sorted(edges.get(node, ())):
            if target not in index:
                yield from connect(target)
                low[node] = min(low[node], low[target])
            elif target in stack:
                low[node] = min(low[node], index[target])
        if low[node] == index[node]:
            group = stack[stack.index(node) :]
            del stack[stack.index(node) :]
            if len(group) > 1 or node in edges.get(node, ()):
                yield group

    for node in sorted(edges):
        if node not in index:
            yield from connect(node)
