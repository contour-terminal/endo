#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Looks for programs that the checker of owners accepts although they are wrong.

It writes small random programs, many of them with mistakes. Each value says when it is made, used and closed. A program
that the checker accepts runs, and what it prints must show that each value is closed once, and not used after that. So
this test does not depend on how the checker sees a program.
"""

import argparse
import concurrent.futures
import os
import random
import re
import subprocess
import sys
import tempfile
from collections import Counter
from pathlib import Path

HEAD = """uses console

own type T closed by T.close = { n: i64 }

module T =
    let close (t: own T): unit = println $"close {t.n}"

own type Pair closed by Pair.close = { first: T; second: T }

module Pair =
    let close (p: own Pair): unit =
        let { first = first; second = second } = p
        ()

let make (n: i64): T =
    println $"make {n}"
    { n = n }

let look (t: T): i64 =
    println $"use {t.n}"
    t.n

let both (a: T) (b: T): i64 = look a + look b
let take (t: own T): unit = println $"use {t.n}"
let pass (t: own T): T = t
let takeFirst (a: own T) (b: T): i64 = look a + look b
let renew (t: mut T) (n: i64): unit = t <- make n
let touch (t: mut T): unit = println $"use {t.n}"
let swap (a: mut T) (b: mut T): unit = println $"use {a.n}"
let some (t: own T): option<T> = Some t
let dup (n: i64) (x: 'a): ('a, 'a) = (x, x)
let same (x: 'a): 'a = x
let run (f: unit -> i64): i64 = f ()
let half (n: i64): option<i64> = if n % 2 == 0 then Some n else None
"""


class Writer:
    """Writes the body of one function."""

    def __init__(self, source: random.Random):
        self.random = source
        self.names: list[tuple[str, bool]] = []  # Each with whether it is a `let mut`.
        self.functions: list[str] = []
        self.count = 0
        self.left = source.randint(3, 11)  # How many statements it may still have.

    def number(self) -> int:
        self.count += 1
        return self.count

    def name(self) -> str:
        return self.random.choice(self.names)[0]

    def variable(self) -> str:
        variables = [name for name, changes in self.names if changes]
        # Now and then one that cannot change.
        return self.random.choice(variables) if variables and self.random.random() < 0.95 else self.name()

    def owner(self, depth: int = 0) -> str:
        """An expression with a new value."""
        choice = self.random.randrange(9)
        if choice < 4 or not self.names or depth > 2:
            return f"(make {self.number()})"
        if choice == 4:
            return f"(pass {self.owner(depth + 1)})"
        if choice == 5:
            return f"(same {self.name()})"
        if choice == 6:
            return f"(if {self.condition()} then {self.owner(depth + 1)} else {self.owner(depth + 1)})"
        return self.name()

    def looked(self) -> str:
        choice = self.random.randrange(7)
        if choice == 0:
            return f"both {self.name()} {self.name()}"
        if choice == 1:
            return f"takeFirst {self.owner()} {self.name()}"
        if choice == 2 and self.functions:
            return f"{self.random.choice(self.functions)} ()"
        if choice == 3:
            return f"run (fun () -> look {self.name()})"
        return f"look {self.name()}"

    def condition(self) -> str:
        return self.random.choice([f"{self.looked()} > 2", "1 == 2", "1 < 2"])

    def block(self, indent: int, size: int) -> list[str]:
        """Some statements, with names that end with them."""
        names, functions = list(self.names), list(self.functions)
        lines = []
        for _ in range(size):
            if self.left > 0:
                self.left -= 1
                lines += self.statement(indent)
        self.names, self.functions = names, functions
        # A block cannot end with a definition.
        return [*lines, " " * indent + "()"]

    def statement(self, indent: int) -> list[str]:
        space = " " * indent
        choice = self.random.randrange(17)
        if choice < 3 or not self.names:
            changes = self.random.random() < 0.6
            name, value = f"v{self.number()}", self.owner()
            self.names.append((name, changes))
            return [f"{space}let {'mut ' if changes else ''}{name} = {value}"]
        if choice < 5:
            return [f"{space}ignore ({self.looked()})"]
        if choice < 7:
            value = self.owner()
            return [f"{space}{value} |> take" if self.random.random() < 0.4 else f"{space}take {value}"]
        if choice == 7:
            return [f"{space}{self.variable()} <- {self.owner()}"]
        if choice == 8:
            return [f"{space}renew (mut {self.variable()}) ({self.looked()})"]
        if choice == 9:
            return [f"{space}swap (mut {self.variable()}) (mut {self.variable()})"]
        if choice == 10:
            name = f"f{self.number()}"
            body = self.random.choice([self.looked(), f"(let _ = {self.variable()} <- {self.owner()} in 1)"])
            self.functions.append(name)
            return [f"{space}let {name} (): i64 = {body}"]
        inner = indent + 4
        if self.random.random() < 0.5 and indent > 4:
            return [f"{space}ignore ({self.looked()})"]
        size = self.random.randint(1, 3)
        if choice == 11:
            return [f"{space}if {self.condition()} then", *self.block(inner, size), f"{space}else", *self.block(inner, size)]
        if choice == 12:
            leave = [" " * inner + "break"] if self.random.random() < 0.4 else []
            return [f"{space}for i{self.number()} in [1..3] do", *self.block(inner, size), *leave]
        if choice == 13:
            return [f"{space}try", *self.block(inner, size), f"{space}finally", *self.block(inner, 1)]
        if choice == 14:
            name = f"v{self.number()}"
            lines = [f"{space}match some {self.owner()} with", f"{space}| Some {name} ->"]
            self.names.append((name, False))
            lines += self.block(inner, size)
            self.names.pop()
            return [*lines, f"{space}| None -> ()"]
        if choice == 15:
            first, second = f"v{self.number()}", f"v{self.number()}"
            value = self.random.choice([f"({self.owner()}, {self.owner()})", f"dup 1 {self.owner()}"])
            self.names += [(first, False), (second, False)]
            return [f"{space}let ({first}, {second}) = {value}"]
        name = f"p{self.number()}"
        return [f"{space}let {name} = {{ first = {self.owner()}; second = {self.owner()} }}", f"{space}ignore (look {name}.first)"]


def program(seed: int) -> str:
    """A program with one function; one in four can leave it early."""
    source = random.Random(seed)
    writer = Writer(source)
    lines = writer.block(4, source.randint(3, 9))
    if source.random() < 0.25:
        lines.insert(source.randrange(len(lines) + 1), "    let early = (half 3)?")
        # Only between statements of the function itself.
        if any(line.startswith("     ") for line in lines[lines.index("    let early = (half 3)?") + 1 :][:1]):
            lines.remove("    let early = (half 3)?")
    return "\n".join([HEAD, "let f (): option<unit> =", *lines, "    Some ()", "", "ignore (f ())", ""])


def mistake(output: str) -> str | None:
    """What is wrong with the values, by what the program has printed."""
    alive: Counter[str] = Counter()
    for line in output.splitlines():
        found = re.fullmatch(r"(make|use|close) (\d+)", line)
        if not found:
            continue
        what, number = found.groups()
        if what == "make":
            alive[number] += 1
        elif alive[number] == 0:
            return f"'{line}', but {number} is not there"
        elif what == "close":
            alive[number] -= 1
    left = [number for number, count in alive.items() if count > 0]
    return f"never closed: {', '.join(left)}" if left else None


def examine(endo: str, seed: int, folder: Path) -> tuple[int, str, str]:
    """The seed, whether the program was refused, right or wrong, and what is wrong."""
    path = folder / f"{seed}.endo"
    path.write_text(program(seed), encoding="utf-8")
    checked = subprocess.run([endo, "check", str(path)], capture_output=True, text=True, timeout=120, check=False)
    if checked.returncode != 0:
        said = checked.stdout + checked.stderr
        return seed, "refused", next((line for line in said.splitlines() if line.startswith("error")), said[:200])
    done = subprocess.run([endo, "--unproven", str(path)], capture_output=True, text=True, timeout=120, check=False)
    wrong = mistake(done.stdout)
    if done.returncode != 0:
        wrong = wrong or f"ends with {done.returncode}: {done.stderr[:300]}"
    return seed, "wrong" if wrong else "right", wrong or ""


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--endo-path", required=True)
    parser.add_argument("--first", type=int, default=0, help="the seed of the first program")
    parser.add_argument("--count", type=int, default=300)
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    parser.add_argument("--reasons", action="store_true", help="count why programs are refused")
    given = parser.parse_args()

    results: Counter[str] = Counter()
    reasons: Counter[str] = Counter()
    with tempfile.TemporaryDirectory() as folder, concurrent.futures.ThreadPoolExecutor(given.jobs) as pool:
        seeds = range(given.first, given.first + given.count)
        for seed, result, what in pool.map(lambda each: examine(given.endo_path, each, Path(folder)), seeds):
            results[result] += 1
            if result == "refused":
                reasons[re.sub(r"'[^']*'|\d+", "…", what)] += 1
            if result == "wrong":
                print(f"--- seed {seed}: {what}\n{program(seed)}")
    if given.reasons:
        for reason, count in reasons.most_common():
            print(f"{count:6} {reason}")
    print(f"{given.count} programs: {results['refused']} refused, {results['right']} right, {results['wrong']} wrong")
    # Without programs of both kinds, it would test nothing.
    if min(results["refused"], results["right"]) * 50 < given.count:
        print("too few programs are refused, or too few are right")
        return 1
    return 1 if results["wrong"] else 0


if __name__ == "__main__":
    sys.exit(main())
