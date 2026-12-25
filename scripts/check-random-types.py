#!/usr/bin/env python3
"""Looks for programs whose types count as proven, and that fail when they run.

Writes random programs with types that depend on values (`Below<3>`, `Vec<i64, 'n>`), conditions inside of other types,
and conditions of function types; every second one is a script that changes variables at its top level, also through
functions and lambdas. A program that `endo check --prove` accepts must not fail when it runs, and none may
lead to a mistake of the compiler itself.
"""

import argparse
import random
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

DEFECTS = ("invalid tree", "not supported yet", "internal error")


def condition(source: random.Random, name: str) -> str:
    return source.choice(
        [f"{name} > 0", f"{name} != 0", f"{name} >= 0", f"{name} > 1", f"{name} > 0 && {name} < 5"]
    )


def types(source: random.Random) -> str:
    low, less = source.choice([0, 1]), source.choice(["<", "<="])
    return f"""uses console

type Below<'n: i64> = i64 where self >= {low} && self {less} 'n
type Vec<'a, 'n: i64> = list<'a> where length self == 'n
type Row<'n: i64> = {{ at: i64 where self >= 0 && self < 'n; w: i64 where {condition(source, "self")} }}

"""


def functions(source: random.Random) -> dict[str, str]:
    """Some of them are always right, some never, and most only for some of the choices."""
    of, to = source.randint(1, 4), source.randint(1, 4)
    pick = source.choice
    return {
        "a": f"""let a (xs: list<i64>) (b: Below<{pick(["(length xs)", str(of)])}>): i64 =
    {pick(["xs[b]", "if b < length xs then xs[b] else 0", "i64 b"])}
""",
        "c": f"""let c (xs: Vec<i64, 'n>) (ys: Vec<i64, 'n>) (b: Below<{pick(["'n", "('n - 1)"])}>): i64 =
    {pick(["xs[b]", "ys[b]", "if b < length ys then xs[b] else 1"])}
""",
        "d": f"""let d (b: Below<{of}>): Below<{to}> =
    {pick(["b", "Below (i64 b)", f"if b < {to} then Below (i64 b) else Below {source.randint(0, 3)}"])}
""",
        "e": f"""let e (o: option<(i64 where {condition(source, "self")})>): i64 =
    match o with
    | Some n -> 100 / {pick(["n", "(n + 1)", "(n - 1)"])}
    | None -> 0
""",
        "f": f"""let f (p: ((i64 where {condition(source, "self")}), i64)): i64 =
    let (x, y) = p
    if y > -9 && y < 9 then 100 / {pick(["x", "y"])} else 0
""",
        "g": f"""let g (h: (i: i64 where {condition(source, "i")}) -> i64) (n: i64): i64 =
    if {condition(source, "n")} then h n else 0
""",
        "q": f"let q (n: i64 where {condition(source, 'n')}): i64 = 60 / n\n",
        "s": f"let s (w: Row<{of}>): i64 = 100 / {pick(['w.w', f'({of} - w.at)'])}\n",
    }


def calls(source: random.Random) -> list[str]:
    def number() -> str:
        return str(source.randint(0, 4))

    def numbers(count: int) -> str:
        return "[" + "; ".join(str(source.randint(0, 9)) for _ in range(count)) + "]"

    count = source.randint(0, 4)
    other = source.choice([count, count, source.randint(0, 4)])
    return [
        f"a {numbers(count)} (Below {number()})",
        f"c (Vec {numbers(count)}) (Vec {numbers(other)}) (Below {number()})",
        f"d (Below {number()})",
        f"e (Some {number()})",
        f"f ({number()}, {number()})",
        f"g q {number()}",
        f"g (fun (x: i64 where {condition(source, 'x')}) -> 60 / x) {number()}",
        f"s {{ at = {number()}; w = {number()} }}",
    ]


def value(source: random.Random) -> str:
    name = source.choice(["n", "m", "i64 s"])
    return source.choice([name, str(source.randint(0, 5)), f"({name} + 1)", f"({name} - 1)", f"({name} % 3)"])


def script(source: random.Random) -> str:
    """The variables `n`, `m` and `s`, and statements that change them in many ways."""
    lines = ["uses console, state", ""]
    lines += [f"let mut {name} = {source.randint(0, 5)}" for name in ("n", "m")]
    lines += [f"let mut s: u8 = {source.randint(0, 5)}", ""]
    # Of a variable that a function changes, nothing is known, and no condition can use it.
    changed, free = source.sample(["n", "m"], 2)
    if source.random() < 0.4:
        lines += [f"let change (to: i64): unit = {changed} <- to", ""]
        change = [f"change {source.randint(0, 5)}"]
    else:
        change = []
    if source.random() < 0.4:
        lines += [f"let later = fun (x: i64) -> if x > 0 && x < 9 then x * 2 else {changed}", ""]
        change += ["println (later 0)"]
    kept = [free] if change else ["n", "m"]
    for _ in range(source.randint(2, 6)):
        name = source.choice(["n", "m"])
        lines += source.choice(
            [
                [f"{name} <- {value(source)}"],
                [f"if {condition(source, name)} then {name} <- {value(source)}"],
                [f"if {condition(source, name)} then", f"    {name} <- {value(source)}", "else", f"    m <- {value(source)}"],
                [f"for i in 1 .. {source.randint(0, 3)} do", f"    if n < 50 && m < 50 then {name} <- {value(source)}"],
                [
                    f"while {kept[0]} > 0 && {kept[0]} < 60 do",
                    f"    decreases {kept[0]} + 1",
                    f"    {kept[0]} <- {kept[0]} - {source.randint(1, 2)}",
                ],
                [f"[1; 2] |> each (fun x -> {changed} <- x)"] if change else [f"println {name}"],
                ["try", f"    {name} <- {value(source)}", "finally", f"    m <- {source.randint(0, 5)}"],
                [f"s <- {source.randint(0, 5)}"],
                [f"println ({value(source)} |> (fun x -> if x > 0 then 60 / x else 1))"],
                [source.choice(change)] if change else [f"println {name}"],
            ]
        )
    lines += [f"println ({source.randint(1, 99)} / {value(source)})", f"assert {condition(source, source.choice(kept))}"]
    return "\n".join(lines) + "\n"


def program(seed: int) -> str:
    source = random.Random(seed)
    if seed % 2 == 0:
        return script(source)
    head, known = types(source), functions(source)
    chosen = source.sample(calls(source), source.randint(1, 2))
    used = {call[0] for call in chosen} | ({"q"} if any(call.startswith("g q") for call in chosen) else set())
    return "\n".join([head, *(known[name] for name in sorted(used)), *(f"println ({call})" for call in chosen)]) + "\n"


def look(endo: str, seed: int) -> tuple[bool, str]:
    """Returns whether the program is proven, and what is wrong. One that is no correct program counts as wrong, too."""
    text = program(seed)
    with tempfile.TemporaryDirectory() as folder:
        file = Path(folder) / "p.endo"
        file.write_text(text, encoding="utf-8")
        proof = subprocess.run([endo, "check", "--prove", file], capture_output=True, text=True, check=False)
        run = subprocess.run([endo, "--unproven", file], capture_output=True, text=True, check=False)
    said = proof.stdout + proof.stderr + run.stderr
    failed = "check failed" in run.stderr
    if any(defect in said for defect in DEFECTS) or (run.returncode != 0 and proof.returncode == 0 and not failed):
        return False, f"seed {seed}, a mistake of endo:\n{text}\n{said}"
    if proof.returncode == 0 and run.returncode != 0:
        return True, f"seed {seed}, proven, but it fails:\n{text}\n{run.stderr}"
    return proof.returncode == 0, ""


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--endo-path", required=True, help="the endo to check, with its solver beside it")
    parser.add_argument("--first", type=int, default=1, help="the first seed")
    parser.add_argument("--count", type=int, default=150, help="how many programs")
    parser.add_argument("--jobs", type=int, default=4, help="how many at once")
    arguments = parser.parse_args()

    seeds = range(arguments.first, arguments.first + arguments.count)
    with ThreadPoolExecutor(arguments.jobs) as pool:
        results = list(pool.map(lambda seed: look(arguments.endo_path, seed), seeds))
    for _, mistake in results:
        if mistake:
            print(mistake, file=sys.stderr)
    proven = sum(is_proven for is_proven, _ in results)
    mistakes = sum(bool(mistake) for _, mistake in results)
    print(f"{len(results)} programs, {proven} proven, {mistakes} wrong")
    # If nothing is proven, this says nothing.
    return 1 if mistakes or proven * 20 < len(results) else 0


if __name__ == "__main__":
    sys.exit(main())
