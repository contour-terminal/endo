#!/usr/bin/env python3
"""Looks for functions with `mut` parameters whose contract counts as proven and is broken when they run.

Writes random functions that change what they are lent, each with a promise about it that is right for one input and
mostly for all. This script computes itself what the functions do. For each program it checks that

- the program prints what was computed, so that every change reaches the caller and nothing else changes;
- a program that `endo check --prove` accepts does not fail for any of its inputs.
"""

import argparse
import random
import re
import subprocess
import sys
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HEAD = """uses console

own type Two = { mut x: i64; mut y: i64 }

let bump (n: mut i64) (k: i64): unit
    requires n >= -100000 && n <= 100000 && k >= -100000 && k <= 100000
    ensures n == old n + k
  = n <- n + k

let swap (m: mut i64) (n: mut i64): unit
    ensures m == old n && n == old m
  =
    let kept = m
    m <- n
    n <- kept

let larger (n: mut i64) (k: i64): unit
    ensures n >= old n && n >= k
  = if n < k then n <- k

let move (t: mut Two) (k: i64): unit
    requires t.x >= -100000 && t.x <= 100000 && k >= -100000 && k <= 100000
    ensures t.x == old t.x + k && t.y == old t.y
  = t.x <- t.x + k

"""

INPUTS = [(0, 0, 0), (1, 2, 3), (-5, 5, 1), (7, 7, 7), (9, -9, 0), (-3, -8, -2), (2, 1, -9), (-9, 9, 9)]

Values = dict[str, int]


class Writer:
    """Writes the body of a function, and what each statement does to the values."""

    def __init__(self, source: random.Random):
        self.random = source
        self.places = ["a", "b"]  # What can be changed.
        self.looks = ["c"]  # What can only be read.
        self.count = 0
        self.left = source.randint(1, 5)

    def term(self) -> tuple[str, "callable"]:
        choice = self.random.randrange(4)
        name = self.random.choice(self.places + self.looks)
        if choice == 0:
            number = self.random.randint(-5, 5)
            return (f"({number})" if number < 0 else str(number)), lambda values: number
        if choice == 1:
            number = self.random.randint(1, 5)
            return f"({name} + {number})", lambda values: values[name] + number
        if choice == 2:
            other = self.random.choice(self.places + self.looks)
            return f"({name} - {other})", lambda values: values[name] - values[other]
        return name, lambda values: values[name]

    def two(self) -> tuple[str, str]:
        first, second = self.random.sample(self.places, 2)
        return first, second

    def block(self, indent: int, size: int) -> tuple[list[str], list]:
        places, looks = list(self.places), list(self.looks)
        lines, steps = [], []
        for _ in range(size):
            if self.left > 0:
                self.left -= 1
                more, step = self.statement(indent)
                lines += more
                steps.append(step)
        self.places, self.looks = places, looks
        return [*lines, " " * indent + "()"], steps

    def statement(self, indent: int) -> tuple[list[str], "callable"]:
        space = " " * indent
        place = self.random.choice(self.places)
        text, value = self.term()
        choice = self.random.randrange(9)
        if choice == 0:

            def assign(values: Values) -> None:
                values[place] = value(values)

            return [f"{space}{place} <- {text}"], assign
        if choice == 1:

            def bump(values: Values) -> None:
                values[place] += value(values)

            return [f"{space}bump (mut {place}) {text}"], bump
        if choice == 2:
            first, second = self.two()

            def swap(values: Values) -> None:
                values[first], values[second] = values[second], values[first]

            return [f"{space}swap (mut {first}) (mut {second})"], swap
        if choice == 3:

            def larger(values: Values) -> None:
                values[place] = max(values[place], value(values))

            return [f"{space}larger (mut {place}) {text}"], larger
        if choice in (4, 5):
            self.count += 1
            name = f"v{self.count}"
            self.places.append(name)

            def define(values: Values) -> None:
                values[name] = value(values)

            return [f"{space}let mut {name} = {text}"], define
        if choice == 6:
            self.count += 1
            name = f"p{self.count}"
            other_text, other = self.term()
            by = self.random.randint(-4, 4)
            self.places += [f"{name}.x", f"{name}.y"]

            def move(values: Values) -> None:
                # Both are read in front of the change.
                values[f"{name}.x"], values[f"{name}.y"] = value(values) + by, other(values)

            made = f"{space}let mut {name} = {{ x = {text}; y = {other_text} }}"
            return [made, f"{space}move (mut {name}) ({by})"], move
        if indent > 8:
            return [f"{space}()"], lambda values: None
        size = self.random.randint(1, 2)
        if choice == 7:
            right, limit = self.term()
            left, steps = self.block(indent + 4, size)
            others, other_steps = self.block(indent + 4, size)

            def choose(values: Values) -> None:
                run(steps if value(values) < limit(values) else other_steps, values)

            return [f"{space}if {text} < {right} then", *left, f"{space}else", *others], choose
        rounds = self.random.randint(1, 3)
        lines, steps = self.block(indent + 4, size)

        def repeat(values: Values) -> None:
            for _ in range(rounds):
                run(steps, values)

        return [f"{space}for _ in [1..{rounds}] do", *lines], repeat


def run(steps: list, values: Values) -> None:
    for step in steps:
        step(values)


def result_of(steps: list, given: tuple[int, int, int]) -> tuple[int, int]:
    values = dict(zip("abc", given))
    run(steps, values)
    return values["a"], values["b"]


def part_of_promise(source: random.Random, steps: list) -> tuple[str, bool]:
    """Something that is right for one of the inputs, and whether it is for all of them."""
    given = source.choice(INPUTS)
    name, other = source.randrange(2), source.randrange(3)
    by = result_of(steps, given)[name] - given[other]
    unequal = by + source.randint(1, 3)
    left, right = "ab"[name], ("old a", "old b", "c")[other]
    text, holds = source.choice(
        [
            (f"{left} == {right} + ({by})", lambda new, old: new == old + by),
            (f"{left} == {right} + ({by})", lambda new, old: new == old + by),
            (f"{left} >= {right} + ({by})", lambda new, old: new >= old + by),
            (f"{left} <= {right} + ({by})", lambda new, old: new <= old + by),
            (f"{left} - {right} != {unequal}", lambda new, old: new - old != unequal),
        ]
    )
    return text, all(holds(result_of(steps, each)[name], each[other]) for each in INPUTS)


def promise(source: random.Random, steps: list) -> str:
    """One or two of these. Most are right for all inputs, if there is something like that."""
    parts = []
    for _ in range(source.randint(1, 2)):
        tries = 1 if source.random() < 0.25 else 30
        for _ in range(tries):
            text, is_right = part_of_promise(source, steps)
            if is_right:
                break
        parts.append(text)
    return " && ".join(parts)


def program(seed: int) -> tuple[str, list[str]]:
    """The program and what it has to print, one line for each input."""
    source = random.Random(seed)
    writer = Writer(source)
    lines, steps = writer.block(4, writer.left)
    limits = " && ".join(f"{name} >= -9 && {name} <= 9" for name in "abc")
    function = [
        "let f (a: mut i64) (b: mut i64) (c: i64): unit",
        f"    requires {limits}",
        f"    ensures {promise(source, steps)}",
        "  =",
        *lines,
        "",
        "let show (x: i64) (y: i64) (z: i64): unit",
        "    requires x >= -9 && x <= 9 && y >= -9 && y <= 9 && z >= -9 && z <= 9",
        "  =",
        "    let mut a = x",
        "    let mut b = y",
        "    f (mut a) (mut b) z",
        '    println $"{a} {b}"',
        "",
    ]
    calls = ["show " + " ".join(f"({value})" for value in given) for given in INPUTS]
    expected = ["{} {}".format(*result_of(steps, given)) for given in INPUTS]
    return HEAD + "\n".join([*function, *calls, ""]), expected


def examine(endo: str, seed: int, folder: Path) -> tuple[int, str, str]:
    """The seed, what became of the program, and why."""
    text, expected = program(seed)
    path = folder / f"{seed}.endo"
    path.write_text(text, encoding="utf-8")

    def start(*arguments: str) -> subprocess.CompletedProcess:
        return subprocess.run([endo, *arguments, str(path)], capture_output=True, text=True, timeout=300, check=False)

    done = start("--unproven")
    printed = done.stdout.splitlines()
    if printed != expected[: len(printed)]:
        return seed, "wrong", f"prints {printed}, and not {expected}"
    if done.returncode == 0 and len(printed) != len(expected):
        return seed, "wrong", f"prints only {printed}"
    if done.returncode not in (0, 1):
        return seed, "wrong", f"ends with {done.returncode}: {done.stderr[:300]}"
    proven = start("check", "--prove")
    if proven.returncode == 0:
        if done.returncode != 0:
            return seed, "wrong", f"is proven, and fails: {done.stderr[:300]}"
        return seed, "proven", ""
    said = proven.stdout + proven.stderr
    reasons = [line for line in said.splitlines() if line.startswith("error")]
    if not printed and start("check").returncode != 0:
        return seed, "refused", reasons[0] if reasons else said[:200]
    return seed, "broken" if done.returncode != 0 else "open", reasons[0] if reasons else said[:200]


def main() -> int:
    parser = argparse.ArgumentParser(description=(__doc__ or "").splitlines()[0])
    parser.add_argument("--endo-path", required=True)
    parser.add_argument("--first", type=int, default=0, help="the first seed")
    parser.add_argument("--count", type=int, default=100)
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--reasons", action="store_true", help="say why programs are not proven")
    arguments = parser.parse_args()

    seen: Counter[str] = Counter()
    reasons: Counter[str] = Counter()
    seeds = range(arguments.first, arguments.first + arguments.count)
    with tempfile.TemporaryDirectory() as name, ThreadPoolExecutor(arguments.jobs) as pool:
        endo = str(Path(arguments.endo_path).resolve())
        for seed, what, why in pool.map(lambda each: examine(endo, each, Path(name)), seeds):
            seen[what] += 1
            if what in ("refused", "open"):
                reasons[f"{what}: {re.sub(chr(39) + '[^' + chr(39) + ']*' + chr(39), '…', why)}"] += 1
            if what == "wrong":
                print(f"--- seed {seed}: {why}\n{program(seed)[0][len(HEAD):]}", flush=True)
    if arguments.reasons:
        for reason, count in reasons.most_common():
            print(f"{count:6} {reason}")
    print(f"{arguments.count} programs: " + ", ".join(f"{seen[what]} {what}" for what in sorted(seen)))
    # Without a proven program, this would say nothing.
    return 1 if seen["wrong"] or not seen["proven"] else 0


if __name__ == "__main__":
    sys.exit(main())
