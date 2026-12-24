#!/usr/bin/env python3
"""Checks that the .endo files are formatted as `endo format` writes them, or formats them.

Usage:
    python3 scripts/check-endo-format.py [--endo-path PATH] [--write]

A file that is to have a syntax error says so with `# expect-parse-error:`, a file that holds several ones
with `# aux-file:`, and one with lines of the prompt with `# mode: prompt`; none of them can be formatted. A part of a file that has to stay as written
stands behind `# endo format off`, with the reason in a comment above it.
"""

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

#: Folders that are not looked at, from the top of the source tree, and why.
NOT_FORMATTED = {
    "build": "what is built",
    "tmp": "scratch files",
    "scripts/speed": "programs that are measured as they are",
    "src/runtime/library": "the library of the runtime, which has declarations without bodies",
    "src/typedtree/testdata": "sources beside their typed trees, which name lines and columns",
}

#: A file with one of these directives is not one program that parses.
NOT_A_PROGRAM = re.compile(r"^# (expect-parse-error:|aux-file:|mode: prompt\b)", re.MULTILINE)

BATCH = 50  # How many files one call of endo gets.


def files() -> list[str]:
    found = []
    for path in sorted(ROOT.rglob("*.endo")):
        name = path.relative_to(ROOT).as_posix()
        if not path.is_file() or any(name.startswith(folder + "/") for folder in NOT_FORMATTED):
            continue
        if not NOT_A_PROGRAM.search(path.read_text(encoding="utf-8")):
            found.append(name)
    return found


def find_endo() -> Path | None:
    name = "endo.exe" if os.name == "nt" else "endo"
    return next((path for path in sorted(ROOT.glob(f"build/*/src/shell/{name}")) if path.is_file()), None)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--endo-path", type=Path, help="path to endo (searched in build/ if omitted)")
    parser.add_argument("--write", action="store_true", help="format the files instead of checking them")
    parser.add_argument("--format-argument", action="append", default=[],
                        help="given to `endo format` in front of the files; can be repeated")
    arguments = parser.parse_args()

    endo = arguments.endo_path.resolve() if arguments.endo_path else find_endo()
    if endo is None or not endo.is_file():
        sys.exit("error: could not find endo. Build it first or use --endo-path.")

    command = [str(endo), "format", *arguments.format_argument, *([] if arguments.write else ["--check"])]
    names = files()
    wrong = False
    for start in range(0, len(names), BATCH):
        run = subprocess.run(command + names[start : start + BATCH], cwd=ROOT, capture_output=True, text=True,
                             encoding="utf-8", errors="replace", check=False)
        # A statement that the formatter keeps because of its own mistake does not change the exit code.
        if run.returncode != 0 or "mistake of endo format" in run.stderr:
            wrong = True
            print(run.stderr, end="", file=sys.stderr)
            if not arguments.write:
                print(run.stdout, end="")
    print(f"{len(names)} files {'formatted' if arguments.write else 'checked'}")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
