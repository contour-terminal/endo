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

HEAD = """uses console, state

own type T closed by T.close = { n: i64 }

module T =
    let close (t: own T): unit = println $"close {t.n}"

own type Pair closed by Pair.close = { first: T; second: T }

module Pair =
    let close (p: own Pair): unit =
CLOSING

let mut serial = 0

let make (n: i64): T =
    serial <- serial + 1
    let id = serial * 1000 + n
    println $"make {id}"
    { n = id }

let look (t: T): i64 =
    println $"use {t.n}"
    t.n

let at (xs: list<i64>) (n: i64): i64 = xs[n]
let both (a: T) (b: T): i64 = look a + look b
let take (t: own T): unit = println $"use {t.n}"
let takeThen (t: own T) (n: i64): unit = println $"use {t.n}"
let pass (t: own T): T = t
let takeFirst (a: own T) (b: T): i64 = look a + look b
let renew (t: mut T) (n: i64): unit = t <- make n

let renewOrStop (t: mut T) (n: i64): unit =
    t <- make 1
    ignore (at [0] n)

let swap (a: mut T) (b: mut T): unit =
    println $"use {a.n}"
    a <- make 2
    println $"use {b.n}"

let some (t: own T): option<T> = Some t
let dup (n: i64) (x: 'a): ('a, 'a) = (x, x)
let dup0 (x: 'a): ('a, 'a) = (x, x)
let getDup (): 'a -> ('a, 'a) = dup0
let same (x: 'a): 'a = x
let steal (x: mut 'a): 'a = x
let keep (x: own 'a) (n: i64): option<'a> = Some x
let ap (g: 'a -> 'b) (x: 'a): 'b = g x
let run (f: unit -> i64): i64 = f ()

type Taker = own T -> unit where 1 == 1

let give (f: Taker) (t: own T): unit = f t
let lookTwice (f: T -> i64) (t: T): i64 = f t + f t

let half (n: i64): option<i64> =
    if n % 2 == 0 then Some n
    else None

let mut top = make 900
"""

# What `Pair.close` does. Only the first one is right.
CLOSING = (
    "        let { first = first; second = second } = p\n        ()",
    '        println "closing"',
    "        let { first = first; second = _ } = p\n        ()",
    '        println $"use {p.first.n}"\n        let { first = a; second = b } = p\n        T.close b',
)


class Writer:
    """Writes the body of one function."""

    def __init__(self, source: random.Random):
        self.random = source
        self.names: list[tuple[str, bool]] = []  # Each with whether it is a `let mut`.
        self.functions: list[str] = []
        self.buffers: list[str] = []
        self.helpers = 0  # How many functions `h0`, `h1`, … stand in front of this one.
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
        choice = self.random.randrange(12)
        if choice < 5 or not self.names or depth > 2:
            return f"(make {self.number()})"
        if choice == 11:
            return f"(steal (mut {self.variable()}))" if self.random.random() < 0.2 else self.name()
        if choice == 10:
            name = f"v{self.number()}"
            return (
                f"(match keep {self.owner(depth + 1)} 1 with "
                f"| Some {name} -> {name} | None -> make {self.number()})"
            )
        if choice == 5:
            return f"(pass {self.owner(depth + 1)})"
        if choice == 7 and self.random.random() < 0.3:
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
        names, functions, buffers = list(self.names), list(self.functions), list(self.buffers)
        lines = []
        for _ in range(size):
            if self.left > 0:
                self.left -= 1
                lines += self.statement(indent)
        self.names, self.functions, self.buffers = names, functions, buffers
        # A block cannot end with a definition.
        return [*lines, " " * indent + "()"]

    def statement(self, indent: int) -> list[str]:
        space = " " * indent
        choice = self.random.randrange(26)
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
        if choice == 17:  # A check that fails in the middle, or not
            stop = self.random.choice([0, 0, 0, 9])
            changes = f"renewOrStop (mut {self.variable()}) {stop}"
            return [space + self.random.choice([changes, f"takeThen {self.owner()} (at [0] {stop})"])]
        if choice == 18:  # One value for two owners
            first, second = f"v{self.number()}", f"v{self.number()}"
            call = self.random.choice(["(getDup ())", "(dup 1)", "ap dup0", "ap (getDup ())"])
            line = f"{space}let ({first}, {second}) = {call} {self.name()}"
            if self.random.random() < 0.3:
                self.names += [(first, False), (second, False)]
                return [line]
            choice = 19
        if choice == 19:  # Function types with a name, and pipes into them
            ways = [
                f"give (Taker take) {self.owner()}",
                f"{self.owner()} |> give (Taker take)",
                f"{self.owner()} |> (take)",
                f"ignore (lookTwice look {self.name()})",
            ]
            return [space + self.random.choice(ways)]
        if choice == 20:  # A function that waits for an argument
            name, value = f"g{self.number()}", self.owner()
            if self.random.random() < 0.3:
                return [f"{space}let {name} = takeThen {value}", f"{space}{name} 1", f"{space}{name} 2"]
            return [f"{space}ignore ({self.looked()})"]
        if choice == 21:  # A name for the whole, while that changes
            name, whole = f"v{self.number()}", self.variable()
            ways = [f"{whole} <- {self.owner()}", f"renew (mut {whole}) 1", f"take {whole}", f"ignore (look {whole})"]
            return [
                f"{space}match {whole} with",
                f"{space}| {name} ->",
                f"{space}    {self.random.choice(ways)}",
                f"{space}    ignore (look {name})",
            ]
        if choice in (22, 23) and self.helpers > 0:
            helper = f"h{self.random.randrange(self.helpers)}"
            return [f"{space}ignore ({helper} {self.owner()} (mut {self.variable()}) {self.name()})"]
        if choice == 24 or (choice == 25 and not self.buffers):
            return self.buffer(space)
        if choice == 25:
            grown, seen = self.random.choice(self.buffers), self.random.choice(self.buffers)
            return [
                f"{space}Buffer.append (mut {grown}) 1",
                f'{space}println $"size {grown} {{Buffer.length {grown}}}"',
                f'{space}println $"same {seen} {{Buffer.length {seen}}}"',
            ]
        inner = indent + 4
        if self.random.random() < 0.5 and indent > 4:
            return [f"{space}ignore ({self.looked()})"]
        size = self.random.randint(1, 3)
        if choice == 11:
            then, otherwise = self.block(inner, size), self.block(inner, size)
            return [f"{space}if {self.condition()} then", *then, f"{space}else", *otherwise]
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
        value = f"{{ first = {self.owner()}; second = {self.owner()} }}"
        return [f"{space}let {name} = {value}", f"{space}ignore (look {name}.first)"]

    def buffer(self, space: str) -> list[str]:
        """A `Buffer`. It has no end that prints, so it says how long it is."""
        name = f"b{self.number()}"
        value = "Buffer.ofList [1]"
        if self.buffers and self.random.random() < 0.3:
            old = self.random.choice(self.buffers)
            value = self.random.choice([old, f"(same {old})", f"(steal (mut {old}))", f"(getDup () {old}).fst"])
        self.buffers.append(name)
        return [f"{space}let mut {name} = {value}", f'{space}println $"size {name} {{Buffer.length {name}}}"']


def program(seed: int) -> str:
    """Up to two functions with owners as parameters, and one that can use them. One in four can leave that early."""
    source = random.Random(seed)
    closing = CLOSING[0] if source.random() < 0.9 else source.choice(CLOSING)
    text = [HEAD.replace("CLOSING", closing)]
    count = helpers = 0
    for index in range(source.choice([0, 1, 1, 2])):
        writer = Writer(source)
        writer.count, writer.helpers, writer.left = count, index, source.randint(1, 4)
        writer.names = [("a", False), ("b", True), ("c", False), ("top", True)]
        lines = writer.block(4, writer.left)[:-1]
        text += [f"let h{index} (a: own T) (b: mut T) (c: T): i64 =", *lines, "    1", ""]
        count, helpers = writer.count, index + 1

    writer = Writer(source)
    writer.count, writer.helpers = count, helpers
    lines = writer.block(4, source.randint(3, 9))
    if source.random() < 0.25:
        # Only between statements of the function itself, and not in front of an arm or an `else`.
        statement = re.compile(r"    (let|ignore|take|renew|swap|give|println) ")
        starts = [at for at, line in enumerate(lines) if statement.match(line)]
        lines.insert(source.choice([0, *starts]), "    let early = (half 3)?")
    return "\n".join([*text, "let f (): option<unit> =", *lines, "    Some ()", "", "ignore (f ())", ""])


def mistake(output: str) -> str | None:
    """What is wrong with the values, by what the program has printed."""
    alive: Counter[str] = Counter()
    lengths: dict[str, str] = {}
    for line in output.splitlines():
        if found := re.fullmatch(r"(size|same) (\w+) (\d+)", line):
            what, name, length = found.groups()
            if what == "same" and lengths.get(name) != length:
                return f"'{line}', but it had {lengths.get(name)}"
            lengths[name] = length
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
    text = program(seed)
    path = folder / f"{seed}.endo"
    path.write_text(text, encoding="utf-8")
    checked = subprocess.run([endo, "check", str(path)], capture_output=True, text=True, timeout=120, check=False)
    if checked.returncode != 0:
        said = checked.stdout + checked.stderr
        return seed, "refused", next((line for line in said.splitlines() if line.startswith("error")), said[:200])
    done = subprocess.run([endo, "--unproven", str(path)], capture_output=True, text=True, timeout=120, check=False)
    wrong = mistake(done.stdout)
    # A check that fails ends the program, but only behind all that has to be closed.
    may_stop = "(at [0] 9)" in text or re.search(r"renewOrStop \(mut \w+\) 9", text)
    if done.returncode != 0 and not (may_stop and done.returncode == 1):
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
