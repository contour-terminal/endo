#!/usr/bin/env python3
"""How long programs take on both engines of one `endo`: today's, and Isoline (`--engine=isoline`).

Each program exists twice, in the old and in the new language, and both have to print the same. What
counts is the processor time of the process and of those that it started, from the start of the process
to its end. The two engines take turns, and so do the programs.

The result is a table for docs/internals/runtime.md, and whether each program stays within its limit. The
programs that work may take 1.2 times the time of today's engine (condition 7 of the switch). The examples
do so little that they show the cost of the start, so they may take 20 ms more (condition 6).

    python3 -I scripts/compare-engines.py --endo build/clang-release/src/shell/endo
    python3 -I scripts/compare-engines.py --endo … --check     # compares only what they print

Needs macOS or Linux, and a Release build. Exit code: 0 within the limit, 1 a program is slower or
wrong, 2 the numbers mean nothing (the machine is busy, or the times vary too much), 3 wrong use.
"""

from __future__ import annotations

import argparse
import datetime
import os
import pathlib
import platform
import signal
import statistics
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass, field

WITHIN, SLOWER, MEANINGLESS, WRONG_USE = 0, 1, 2, 3

# The engines, with the arguments in front of the file.
ENGINES = {"today": [], "isoline": ["--engine=isoline"]}

# One for each kind of work; the files are NAME.old.endo and NAME.new.endo in the folder of --programs.
WORK = ["numbers", "lists", "strings", "records", "recursion", "matching"]

# Programs of examples/ that print the same in both languages. The others print something else on purpose,
# see the README of the new ones. file_io would measure the disk.
EXAMPLES = ["basics", "fizzbuzz", "functions", "lazy_evaluation", "lazy_sequences", "pattern_matching",
            "temperature", "type_annotations", "validation"]

START = "start"  # does nothing but print a number, so it shows what the start costs
RUN_LIMIT_SECONDS = 60
FEWEST_ROUNDS = 5
BUSY_LOAD_PER_CORE = 0.35  # one of the 10 cores of a quiet machine is ours
WIDEST_SPREAD = 1.15  # how much longer the median may be than the smallest
LEAST_WORK = 0.005  # seconds; with less than that, a time without the start is mostly noise


@dataclass
class Program:
    name: str
    files: dict[str, pathlib.Path]
    works: bool = False  # so that its time is more than that of the start
    times: dict[str, list[float]] = field(default_factory=lambda: {engine: [] for engine in ENGINES})

    def smallest(self, engine: str) -> float:
        return min(self.times[engine])

    def median(self, engine: str) -> float:
        return statistics.median(self.times[engine])

    def ratio(self) -> float:
        return self.smallest("isoline") / self.smallest("today")

    def more(self) -> float:
        """How many seconds Isoline takes more."""
        return self.smallest("isoline") - self.smallest("today")

    def is_within(self, limits: argparse.Namespace) -> bool:
        return self.ratio() <= limits.times if self.works else self.more() * 1000 <= limits.more

    def limit(self, limits: argparse.Namespace) -> str:
        return f"{limits.times:g} times" if self.works else f"{limits.more:g} ms more"

    def spread(self) -> float:
        return max(self.median(engine) / self.smallest(engine) for engine in ENGINES)


@dataclass
class Run:
    seconds: float  # of processor time
    code: int
    output: bytes


def run(endo: pathlib.Path, arguments: list[str], file: pathlib.Path, folder: str) -> Run:
    """Runs a program in a folder of its own, without the configuration of the user."""
    environment = {"PATH": "/usr/bin:/bin", "HOME": folder, "TMPDIR": folder, "LANG": "en_US.UTF-8"}
    with tempfile.TemporaryFile(dir=folder) as output:
        process = subprocess.Popen([endo, *arguments, file], cwd=folder, env=environment,
                                   stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT)
        signal.signal(signal.SIGALRM, lambda *_: process.kill())
        signal.alarm(RUN_LIMIT_SECONDS)
        _, status, usage = os.wait4(process.pid, 0)
        signal.alarm(0)
        process.returncode = os.waitstatus_to_exitcode(status)
        output.seek(0)
        return Run(usage.ru_utime + usage.ru_stime, process.returncode, output.read())


def programs_in(arguments: argparse.Namespace, folder: str) -> list[Program]:
    old, new = pathlib.Path(folder, "start.old.endo"), pathlib.Path(folder, "start.new.endo")
    old.write_text("println 1\n")
    new.write_text("uses console\n\nprintln 1\n")
    programs = [Program(START, {"today": old, "isoline": new})]
    for name in WORK:
        programs.append(Program(name, {"today": arguments.programs / f"{name}.old.endo",
                                       "isoline": arguments.programs / f"{name}.new.endo"},
                                works=True))
    for name in EXAMPLES:
        programs.append(Program(f"examples/{name}",
                                {"today": arguments.repository / "examples" / f"{name}.endo",
                                 "isoline": arguments.repository / "data/strict/examples" / f"{name}.endo"}))
    return programs


def mistakes_in(endo: pathlib.Path, program: Program, folder: str) -> list[str]:
    """What is wrong if both engines run a program once."""
    runs = {engine: run(endo, options, program.files[engine], folder) for engine, options in ENGINES.items()}
    mistakes = [f"{program.name}: ended with {each.code} on {engine}: {each.output[:300].decode(errors='replace')}"
                for engine, each in runs.items() if each.code != 0]
    if not mistakes and not runs["today"].output:
        mistakes.append(f"{program.name}: prints nothing")
    if not mistakes and runs["today"].output != runs["isoline"].output:
        mistakes.append(f"{program.name}: the engines print different things")
    return mistakes


def build_type_of(endo: pathlib.Path) -> str | None:
    """The build type in the CMakeCache.txt of the build folder; nothing if there is none."""
    for folder in endo.parents:
        cache = folder / "CMakeCache.txt"
        if cache.is_file():
            for line in cache.read_text(errors="replace").splitlines():
                if line.startswith("CMAKE_BUILD_TYPE:"):
                    return line.partition("=")[2]
    return None


def load_per_core() -> float:
    return os.getloadavg()[0] / (os.cpu_count() or 1)


def measure(endo: pathlib.Path, programs: list[Program], folder: str, seconds: float) -> int:
    """Runs rounds until the time is over. A round runs each program on both engines."""
    end = time.monotonic() + seconds
    rounds = 0
    longest = 0.0
    while rounds < FEWEST_ROUNDS or time.monotonic() + longest < end:
        begin = time.monotonic()
        # Whoever comes second finds warm caches, so that changes with each round.
        order = list(ENGINES.items())[:: 1 if rounds % 2 == 0 else -1]
        for program in programs:
            for engine, options in order:
                result = run(endo, options, program.files[engine], folder)
                if result.code != 0:
                    sys.exit(f"{program.name} ended with {result.code} on {engine} in round {rounds + 1}")
                program.times[engine].append(result.seconds)
        longest = max(longest, time.monotonic() - begin)
        rounds += 1
    return rounds


def table(programs: list[Program], limits: argparse.Namespace) -> str:
    start = programs[0]
    lines = ["| Program | Today, smallest | median | Isoline, smallest | median | Isoline / today | Without the start "
             "| Isoline takes more | Limit | Within |",
             "|---|---|---|---|---|---|---|---|---|---|"]
    for program in programs:
        cells = [f"`{program.name}`"]
        for engine in ENGINES:
            cells += [f"{program.smallest(engine) * 1000:.1f} ms", f"{program.median(engine) * 1000:.1f} ms"]
        cells.append(f"{program.ratio():.2f}")
        work = {engine: program.smallest(engine) - start.smallest(engine) for engine in ENGINES}
        cells.append(f"{work['isoline'] / work['today']:.2f}" if min(work.values()) >= LEAST_WORK else "–")
        cells += [f"{program.more() * 1000:+.1f} ms", program.limit(limits),
                  "yes" if program.is_within(limits) else "**no**"]
        lines.append(f"| {' | '.join(cells)} |")
    return "\n".join(lines)


def doubts(programs: list[Program], loads: list[float]) -> list[str]:
    """Why the numbers mean nothing."""
    reasons = []
    if max(loads) > BUSY_LOAD_PER_CORE:
        reasons.append(f"the machine is busy: a load of {max(loads):.2f} for each core, at most "
                       f"{BUSY_LOAD_PER_CORE} is fine")
    for program in programs:
        if program.times["today"] and program.spread() > WIDEST_SPREAD:
            reasons.append(f"{program.name}: the median is {program.spread():.2f} times the smallest, at most "
                           f"{WIDEST_SPREAD} is fine")
    return reasons


def announce_doubts(reasons: list[str]) -> None:
    print("\n*** THESE NUMBERS MEAN NOTHING. Do not copy them into the documentation. ***")
    for reason in reasons:
        print(f"  - {reason}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--endo", type=pathlib.Path, required=True, help="a Release build that has both engines")
    parser.add_argument("--repository", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parent.parent,
                        help="has examples/ and data/strict/examples/ (default: that of this script)")
    parser.add_argument("--programs", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parent / "speed",
                        help="has the programs for each kind of work (default: speed/ beside this script)")
    parser.add_argument("--seconds", type=float, default=55, help="how long to measure (default: 55)")
    parser.add_argument("--times", type=float, default=1.2,
                        help="how many times as long a program that works may take (default: 1.2)")
    parser.add_argument("--more", type=float, default=20,
                        help="how many milliseconds more the start and the examples may take (default: 20)")
    parser.add_argument("--check", action="store_true", help="only compare what the programs print")
    parser.add_argument("--anyway", action="store_true", help="measure although the machine is busy")
    arguments = parser.parse_args()
    endo = arguments.endo.resolve()
    arguments.programs, arguments.repository = arguments.programs.resolve(), arguments.repository.resolve()

    build_type = build_type_of(endo)
    if not arguments.check and build_type not in (None, "Release"):
        print(f"{endo} is a build of the type {build_type}; only Release counts", file=sys.stderr)
        return WRONG_USE

    with tempfile.TemporaryDirectory(prefix="endo-speed-") as folder:
        programs = programs_in(arguments, folder)
        missing = [file for program in programs for file in program.files.values() if not file.is_file()]
        if missing or not endo.is_file():
            print("missing: " + ", ".join(map(str, missing or [endo])), file=sys.stderr)
            return WRONG_USE

        loads = [load_per_core()]
        if not arguments.check and not arguments.anyway and (reasons := doubts(programs, loads)):
            print("Not measured: " + "; ".join(reasons) + ". --anyway measures all the same.", file=sys.stderr)
            return MEANINGLESS

        # This also warms up what the system remembers of the files.
        mistakes = [mistake for program in programs for mistake in mistakes_in(endo, program, folder)]
        if mistakes:
            print("\n".join(mistakes), file=sys.stderr)
            return SLOWER
        if arguments.check:
            print(f"{len(programs)} programs print the same on both engines")
            return WITHIN
        rounds = measure(endo, programs, folder, arguments.seconds)
        loads.append(load_per_core())

    print(f"Processor time of the whole process, {rounds} runs of each program on each engine, which took turns; "
          f"{datetime.date.today()}, {platform.system()} {platform.release()} on {platform.machine()}, "
          f"{os.cpu_count()} cores, load average {loads[0] * (os.cpu_count() or 1):.1f} before and "
          f"{loads[1] * (os.cpu_count() or 1):.1f} after; build type {build_type or 'not known'}.\n")
    print(table(programs, arguments))
    if reasons := doubts(programs, loads):
        announce_doubts(reasons)
        return MEANINGLESS
    slower = [program.name for program in programs if not program.is_within(arguments)]
    if slower:
        print("\nOver the limit: " + ", ".join(slower))
        return SLOWER
    print("\nEvery program stays within its limit.")
    return WITHIN


if __name__ == "__main__":
    sys.exit(main())
