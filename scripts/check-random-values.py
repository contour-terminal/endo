#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Looks for programs that do something else if their values are counted instead of collected.

It writes random programs with values of all kinds: texts, lists, records, unions, options, function values that keep
something, cells, lazy values and sequences, in loops that end early and functions that return early. Each runs with both
kinds of memory, and has to print the same. With counted values, freed memory is filled, so that a value that is used
after its end is noticed.
"""

import argparse
import concurrent.futures
import os
import random
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HEAD = """# mode: check
# expect: none of this

uses console, state, gc, diverge

type R = { name: str; items: list<i64>; more: option<str> }
gc type N = { tag: str; to: ref<option<N>>; load: list<str> }
type U = | Empty | One of str | Two of left: list<str> * right: R

let rec keepShort (taken: list<'a>) (left: i64) (xs: list<'a>): list<'a> =
    match xs with
    | [] -> taken
    | first :: rest -> if left <= 0 then taken else keepShort (first :: taken) (left - 1) rest

let short (xs: list<'a>): list<'a> = keepShort [] 6 xs
let fresh (n: i64): N = { tag = $"n{n}"; to = ref None; load = [$"l{n}"; "m"] }
let join2 (a: N) (b: N): N =
    a.to <- Some b
    b.to <- Some a
    a
let around (n: N): N =
    n.to <- Some n
    n
let after (n: N): N = match n.to.value with | Some other -> other | None -> n
let nameOf (n: N): str = n.tag
let cut (text: str): str = if byte_length text > 60 then "cut" else text
let small (n: i64): i64 = n % 1000
let rec grow (text: str) (left: i64): str = if left <= 0 then text else grow (text + "abcdefg") (left - 1)
# The heap has objects of its own for up to about 2,000 bytes.
let wide (n: i64): str = grow "" (n % 320)
let rec flat (taken: list<'a>) (groups: list<('k, list<'a>)>): list<'a> =
    match groups with
    | [] -> taken
    | (_, xs) :: rest -> flat (taken @ xs) rest
let regrouped (key: 'a -> 'k) (xs: list<'a>): list<'a> = flat [] (groupBy key xs)
let known = fresh 0
"""

# What a program can be too large for.
LIMITS = ("out of memory", "compiled code too large")

# With both sanitizers, one takes up to 15 s on a busy machine.
SECONDS_FOR_ONE = 60

TYPES = ["N", "i64", "str", "bool", "list<i64>", "list<str>", "option<str>", "option<list<str>>", "(str, i64)", "R", "U",
         "list<R>", "list<option<str>>", "(list<str>, R)"]


# What a text can show: an N leads to itself.
SHOWN = [kind for kind in TYPES if kind != "N"]

# Of each, an empty value whose type is known.
EMPTY = {kind: f"no{number}" for number, kind in enumerate(each for each in TYPES if each[0] in "lo")}


def element(kind: str) -> str:
    return kind[kind.index("<") + 1:-1]


class Writer:
    """Writes one function. Each name is known with its type."""

    def __init__(self, source: random.Random, functions: dict[str, tuple[list[str], str]]):
        self.source = source
        self.functions = functions
        self.names: list[tuple[str, str, bool]] = []  # name, type, whether it can change
        self.count = 0
        self.is_pure = False  # in a `lazy` or `seq`, which cannot use a `ref`

    def new(self) -> str:
        self.count += 1
        return f"v{self.count}"

    def known(self, kind: str) -> list[str]:
        return [name for name, its, _ in self.names if its == kind]

    def simple(self, kind: str) -> str:
        """An expression without anything around it."""
        pick = self.source.random
        if self.known(kind) and pick() < 0.7:
            return self.source.choice(self.known(kind))
        if kind == "i64":
            return str(self.source.randrange(20))
        if kind == "str":
            return f'"{self.source.choice("abcde")}"'
        if kind == "bool":
            return self.source.choice(["true", "false"])
        return self.least(kind)

    def least(self, kind: str) -> str:
        """A value that needs no other name."""
        if kind == "R":
            return '{ name = "r"; items = [1]; more = Some "m" }'
        if kind == "N":
            return "known"
        if kind == "U":
            return self.source.choice(["Empty", '(One "u")'])
        if kind.startswith("("):
            return "(" + ", ".join(self.simple(each) for each in parts(kind)) + ")"
        if kind.startswith("option"):
            return self.source.choice([EMPTY[kind], f"(Some {self.simple(element(kind))})"])
        return self.source.choice([EMPTY[kind], f"[{self.simple(element(kind))}]"])

    def make(self, kind: str, depth: int) -> str:
        """An expression that makes a new value."""
        some = self.source
        if depth <= 0:
            return self.simple(kind)
        inner = lambda wanted: self.expression(wanted, depth - 1)
        if kind == "i64":
            return some.choice([
                lambda: f"small ({inner('i64')} * 3 + {inner('i64')})", lambda: f"byte_length ({inner('str')})",
                lambda: f"length ({inner(some.choice(['list<i64>', 'list<str>', 'list<R>']))})"])()
        if kind == "str":
            return some.choice([
                lambda: f'cut $"{{{self.simple("str")}}}-{{{self.simple("i64")}}}"', lambda: f"cut (toText ({inner(some.choice(SHOWN))}))",
                lambda: f"wide ({inner('i64')} * 7)",
                lambda: f"({inner('R')}).name" if self.is_pure else f"nameOf ({inner('N')})"])()
        if kind == "bool":
            wanted = some.choice(["i64", "str", "list<str>", "R", "option<str>", "U"])
            return f"({inner(wanted)}) == ({inner(wanted)})"
        if kind == "R":
            if self.known("R") and some.random() < 0.4:
                field, its = some.choice([("name", "str"), ("items", "list<i64>"), ("more", "option<str>")])
                return f"{{ {some.choice(self.known('R'))} with {field} = {inner(its)} }}"
            return f"{{ name = {inner('str')}; items = {inner('list<i64>')}; more = {inner('option<str>')} }}"
        if kind == "U":
            return some.choice([lambda: "Empty", lambda: f"One ({inner('str')})",
                                lambda: f"Two ({inner('list<str>')}, {inner('R')})"])()
        if kind == "N":
            return some.choice([lambda: f"fresh ({inner('i64')})", lambda: f"after ({inner('N')})",
                                lambda: f"join2 ({inner('N')}) ({inner('N')})", lambda: f"around ({inner('N')})"])()
        if kind.startswith("option"):
            return f"Some ({inner(element(kind))})" if some.random() < 0.75 else EMPTY[kind]
        if kind.startswith("("):
            return "(" + ", ".join(inner(each) for each in parts(kind)) + ")"
        its = element(kind)
        ways = [lambda: "[" + "; ".join(inner(its) for _ in range(some.randrange(1, 4))) + "]",
                lambda: f"short (({inner(its)}) :: ({inner(kind)}))",
                lambda: f"filter ({self.function(its, 'bool')}) ({inner(kind)})",
                lambda: f"distinct ({inner(kind)} @ {inner(kind)})",
                lambda: f"regrouped ({self.function(its, some.choice(['i64', 'str', 'list<i64>', 'option<str>']))}) "
                        f"({inner(kind)} @ {inner(kind)})"]
        other = some.choice([each for each in TYPES if each.startswith("list")])
        ways.append(lambda: f"map ({self.function(element(other), its)}) ({inner(other)})")
        return some.choice(ways)()

    def function(self, given: str, wanted: str) -> str:
        """A function value, which keeps the names that it uses and that do not change."""
        outside, self.names = self.names, [each for each in self.names if not each[2]]
        name = self.new()
        self.names.append((name, given, False))
        body = self.expression(wanted, 1)
        self.names = outside
        return f"fun ({name}: {given}) -> {body}"

    def expression(self, kind: str, depth: int) -> str:
        some = self.source
        if depth <= 0 or some.random() < 0.3:
            return self.simple(kind)
        if some.random() < 0.15:
            return (f"(if {self.expression('bool', depth - 1)} then {self.expression(kind, depth - 1)} "
                    f"else {self.expression(kind, depth - 1)})")
        fitting = [name for name, (_, result) in self.functions.items() if result == kind]
        if fitting and some.random() < 0.3:
            name = some.choice(fitting)
            given = " ".join(f"({self.expression(each, depth - 1)})" for each in self.functions[name][0])
            return f"({name} {given})"
        if some.random() < 0.08:
            return f"({self.function('i64', kind)}) {some.randrange(9)}"
        return self.make(kind, depth)

    def block(self, indent: int, size: int, is_loop: bool) -> list[str]:
        """Statements, whose names end with them."""
        before = list(self.names)
        lines = [line for _ in range(size) for line in self.statement(indent, is_loop)]
        self.names = before
        return lines

    def pure(self, write) -> str:
        """Writes something that has to end and cannot use a `ref`. Nothing says that of the functions."""
        known, names, self.functions = self.functions, self.names, {}
        self.names, self.is_pure = [each for each in names if each[1] != "N"], True
        text = write()
        self.functions, self.names, self.is_pure = known, names, False
        return text

    def inside(self, write) -> str:
        """Writes something that keeps the names it uses, so none of them may change."""
        outside, self.names = self.names, [each for each in self.names if not each[2]]
        text = write()
        self.names = outside
        return text

    def let(self, indent: int, kind: str, value: str, can_change: bool = False) -> str:
        name = self.new()
        self.names.append((name, kind, can_change))
        return f"{' ' * indent}let {'mut ' if can_change else ''}{name}: {kind} = {value}"

    def statement(self, indent: int, is_loop: bool) -> list[str]:
        some = self.source
        room = " " * indent
        kind = some.choice(TYPES)
        changing = [(name, its) for name, its, can_change in self.names if can_change]
        what = some.randrange(15)
        if what < 3:
            return [self.let(indent, kind, self.expression(kind, 3), some.random() < 0.5)]
        if what < 5 and changing:
            name, its = some.choice(changing)
            return [f"{room}{name} <- {self.expression(its, 3)}"]
        if what == 5 and indent < 12:
            decided = self.expression("bool", 2)
            return [f"{room}if {decided} then", *self.block(indent + 4, 2, is_loop), f"{room}    ()",
                    f"{room}else", *self.block(indent + 4, 1, is_loop), f"{room}    ()"]
        if what in (6, 7) and indent < 12:
            its = some.choice([each for each in TYPES if each.startswith("list")])
            if some.random() < 0.3:
                values = f"seq {{ yield! {self.inside(lambda: self.pure(lambda: self.expression(its, 2)))} }}"
            else:
                values = self.expression(its, 2)
            outside = list(self.names)
            name = self.new()
            self.names.append((name, element(its), False))
            lines = [f"{room}for {name} in {values} do", *self.block(indent + 4, 3, True), f"{room}    ()"]
            self.names = outside
            return lines
        if what == 8 and is_loop:
            return [f"{room}if {self.expression('bool', 1)} then {some.choice(['break', 'continue'])}"]
        if what == 9 and indent < 12:
            subject = self.expression("U", 2)
            one, left, right = self.new(), self.new(), self.new()
            outside = list(self.names)
            lines = [f"{room}match {subject} with", f"{room}| Empty -> ()", f"{room}| One {one} ->"]
            self.names = [*outside, (one, "str", False)]
            lines += [*self.block(indent + 4, 1, is_loop), f"{room}    ()", f"{room}| Two ({left}, {right}) ->"]
            self.names = [*outside, (left, "list<str>", False), (right, "R", False)]
            lines += [*self.block(indent + 4, 2, is_loop), f"{room}    ()"]
            self.names = outside
            return lines
        if what == 10:
            cell = self.new()
            value = self.expression(kind, 2)
            other = self.expression(kind, 2)
            return [f"{room}let {cell}: ref<{kind}> = ref ({value})", f"{room}{cell}.value <- {other}",
                    self.let(indent, kind, f"{cell}.value")]
        if kind == "N":
            kind = "R"  # what follows cannot use a `ref`
        if what > 12 and 0 < indent < 8:
            return self.buffer(indent, kind, is_loop)
        if what == 11:
            late = self.new()
            value = self.inside(lambda: self.pure(lambda: self.expression(kind, 2)))
            line = f"{room}let {late}: lazy<{kind}> = lazy ({value})"
            return [line, self.let(indent, kind, f"force {late}")] if some.random() < 0.8 else [line]
        outside, self.names = self.names, [each for each in self.names if not each[2]]
        lines = [f"{room}let {self.new()}: seq<{kind}> = seq {{"]
        for _ in range(some.randrange(1, 4)):
            lines.append(f"{room}    yield {self.pure(lambda: self.expression(kind, 2))}")
        lines.append(f"{room}}}")
        name = lines[0].split()[1].rstrip(":")
        self.names = outside
        if f"list<{kind}>" in TYPES:
            lines.append(self.let(indent, f"list<{kind}>", f"Seq.take {some.randrange(5)} {name}"))
        return lines


    def buffer(self, indent: int, kind: str, is_loop: bool) -> list[str]:
        """A buffer whose elements come and go."""
        some, room, name = self.source, " " * indent, self.new()
        # The type, as nothing else may say it.
        first = "; ".join(self.expression(kind, 1) for _ in range(some.randrange(4)))
        lines = [f"{room}let mut {name}: Buffer<{kind}> = Buffer.ofList [{first}]"]
        for _ in range(some.randrange(2, 7)):
            index = f"({self.expression('i64', 1)} % 4)"
            what = some.randrange(6)
            if what < 2:
                lines.append(f"{room}Buffer.append (mut {name}) ({self.expression(kind, 2)})")
            elif what == 2:
                lines.append(f"{room}ignore (Buffer.set (mut {name}) {index} ({self.expression(kind, 2)}))")
            elif what == 3:
                lines.append(f"{room}ignore (Buffer.swap (mut {name}) {index} {some.randrange(3)})")
            else:
                asked = f"Buffer.get {name} {index}" if some.random() < 0.6 else f"Buffer.pop (mut {name})"
                outside, taken = list(self.names), self.new()
                lines += [f"{room}match {asked} with", f"{room}| Some {taken if some.random() < 0.9 else '_'} ->"]
                if f"Some {taken}" in lines[-1]:
                    self.names.append((taken, kind, False))
                lines += [*self.block(indent + 4, some.randrange(1, 3), is_loop), f"{room}    ()"]
                self.names = outside
                lines += [f"{room}| None ->", *self.block(indent + 4, 1, is_loop), f"{room}    ()"]
        if f"list<{kind}>" in TYPES:
            lines.append(self.let(indent, f"list<{kind}>", f"Buffer.toList {name}"))
        else:
            lines.append(self.let(indent, "i64", f"Buffer.length {name}"))
        return lines


def parts(kind: str) -> list[str]:
    """The types in a tuple."""
    found, depth, start = [], 0, 1
    for index, sign in enumerate(kind):
        depth += {"(": 1, "<": 1, ")": -1, ">": -1}.get(sign, 0)
        if (sign == "," and depth == 1) or index == len(kind) - 1:
            found.append(kind[start:index].strip())
            start = index + 1
    return found


def program(seed: int) -> str:
    source = random.Random(seed)
    functions: dict[str, tuple[list[str], str]] = {}
    lines = [HEAD, *(f"let {name}: {kind} = {'[]' if kind[0] == 'l' else 'None'}" for kind, name in EMPTY.items()), ""]
    for number in range(4):
        writer = Writer(source, dict(functions))
        given = [source.choice(TYPES) for _ in range(source.randrange(1, 4))]
        wanted = source.choice(SHOWN)
        names = [writer.new() for _ in given]
        writer.names = [(name, kind, False) for name, kind in zip(names, given)]
        shown = " ".join(f"({name}: {kind})" for name, kind in zip(names, given))
        lines.append(f"let f{number} {shown}: {wanted} =")
        lines += [line for _ in range(6) for line in writer.statement(4, False)]
        lines += [f"    {writer.expression(wanted, 3)}", ""]
        functions[f"f{number}"] = (given, wanted)
    writer = Writer(source, {})
    for name, (given, _) in functions.items():
        for _ in range(3):
            lines.append(f"println ({name} " + " ".join(f"({writer.make(each, 3)})" for each in given) + ")")
    return "\n".join(lines) + "\n"


def outputs(runner: str, folder: Path, options: list[str]) -> dict[str, str]:
    """What each program prints, as the test runner says it when that is not what a test expects."""
    try:
        done = subprocess.run([runner, "--dir", str(folder), *options], capture_output=True, text=True,
                              timeout=SECONDS_FOR_ONE * len(list(folder.iterdir())), check=False)
    except subprocess.TimeoutExpired:
        return {"the runner": f"did not end, with the programs in {sorted(each.name for each in folder.iterdir())}"}
    text = re.sub(r"\x1b\[[0-9;]*m", "", done.stdout)
    found = {}
    for piece in re.split(r"\n  (?=FAIL|PASS|SKIP)", "\n" + text)[1:]:
        name = re.match(r"\w+ +(\S+)", piece)
        said = piece[name.end():]
        found[name.group(1)] = re.sub(r"^ \([\d.]+ ?\w*s\)", "", said).split("\n\nResults:")[0].strip()
    if done.returncode not in (0, 1):
        found["the runner"] = f"ended with {done.returncode}: {done.stderr[-500:]}"
    return found


def examine(runner: str, seeds: range) -> tuple[int, list[str]]:
    """How many programs ran, and what is wrong."""
    with tempfile.TemporaryDirectory() as name:
        folder = Path(name)
        for seed in seeds:
            (folder / f"{seed}.endo").write_text(program(seed), encoding="utf-8")
        collected = outputs(runner, folder, ["--collected"])
        counted = outputs(runner, folder, [])
    wrong = []
    ran = 0
    for each in sorted(collected.keys() | counted.keys()):
        expected, found = collected.get(each, "nothing"), counted.get(each, "nothing")
        # Some programs are too large for the memory of a test, or for the machine code of one function. Which of the two
        # says so first depends on the memory, but one that counts has to run whatever the other one can.
        if any(limit in expected for limit in LIMITS):
            continue
        ran += "Output mismatch" in expected
        if expected != found:
            wrong.append(f"--- {each}\ncollected: {expected[:1500]}\ncounted:   {found[:1500]}")
        elif "Output mismatch" not in expected:
            wrong.append(f"--- {each}\ndoes not run: {expected[:600]}")
    return ran, wrong


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--runner", required=True, help="the endo-test of the build")
    parser.add_argument("--first", type=int, default=0, help="the seed of the first program")
    parser.add_argument("--count", type=int, default=400, help="how many programs; 2,000 take a release build a minute")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    parser.add_argument("--show", type=int, help="only write the program of this seed")
    given = parser.parse_args()
    if given.show is not None:
        print(program(given.show), end="")
        return 0
    size = 10
    ranges = [range(first, min(first + size, given.first + given.count))
              for first in range(given.first, given.first + given.count, size)]
    ran, wrong = 0, []
    with concurrent.futures.ThreadPoolExecutor(given.jobs) as pool:
        for count, found in pool.map(lambda seeds: examine(given.runner, seeds), ranges):
            ran += count
            wrong += found
    print("\n".join(wrong[:20]))
    print(f"{given.count} programs: {ran} ran, {len(wrong)} wrong")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
