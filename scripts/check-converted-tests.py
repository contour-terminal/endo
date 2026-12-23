#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Check the conversion of the old tests in tests/ to the strict ones in tests-strict/.

Usage: check-converted-tests.py [folder ...]

A folder is a name such as `lists`. Without one, every folder of tests/ is checked. The files
tests-strict/<folder>/not-converted.txt and differences.txt have a line `name: reason` for each file;
empty lines and lines that start with # are left out.

Every file of tests/<folder>/ needs a twin with the same path in tests-strict/<folder>/, or a line
in not-converted.txt. The twin expects the same output, exit code and warnings, or the file has a line
in differences.txt. A test that expects an error stays one, unless the twin expects a warning instead
and has a line in differences.txt.

Prints one line for each mistake and exits with 1 if there is any.
"""

import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
OLD = ROOT / "tests"
NEW = ROOT / "tests-strict"
NOT_CONVERTED = "not-converted.txt"
DIFFERENCES = "differences.txt"


def expectations(path):
    """What a test expects: whether it is an error test, and what its output, exit code and warnings are."""
    output, exit_code, nonempty, error, warnings = [], "0", False, False, []
    for line in path.read_text(encoding="utf-8").splitlines():
        if not line.startswith("#"):
            continue
        key, _, value = line[1:].strip().partition(":")
        value = value.removeprefix(" ")
        if key == "expect":
            output.append(value.rstrip())
        elif key == "expect-exit":
            exit_code = value.strip()
        elif key == "expect-nonempty":
            nonempty = True
        elif key == "expect-warning":
            warnings.append(value.rstrip())
        elif key in ("expect-error", "expect-parse-error"):
            error = True
    while output and not output[-1]:  # endo-test ignores trailing line breaks
        output.pop()
    return error, (output, exit_code, nonempty, warnings)


def read_list(path, mistakes):
    """The file names of a list, each with `.endo`."""
    names = set()
    if not path.exists():
        return names
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        name, colon, reason = line.partition(":")
        name = name.strip().removesuffix(".endo") + ".endo"
        where = f"{path.relative_to(ROOT)}:{number}"
        if not colon or not reason.strip():
            mistakes.append(f"{where}: no reason")
        if name in names:
            mistakes.append(f"{where}: {name} is listed twice")
        names.add(name)
    return names


def check(folder):
    mistakes = []
    old, new = OLD / folder, NEW / folder
    if not old.is_dir():
        return [f"tests/{folder}: no such folder"]
    not_converted = read_list(new / NOT_CONVERTED, mistakes)
    differences = read_list(new / DIFFERENCES, mistakes)
    files = {path.relative_to(old).as_posix() for path in old.rglob("*.endo")}
    for name in sorted(files):
        twin = new / name
        label = f"tests-strict/{folder}/{name}"
        if not twin.exists():
            if name not in not_converted:
                mistakes.append(f"{label}: missing, and not listed in {NOT_CONVERTED}")
            if name in differences:
                mistakes.append(f"{label}: listed in {DIFFERENCES}, but there is no twin")
            continue
        if name in not_converted:
            mistakes.append(f"{label}: listed in {NOT_CONVERTED}, but there is a twin")
        old_error, old_expected = expectations(old / name)
        new_error, new_expected = expectations(twin)
        differs = old_expected != new_expected or old_error != new_error
        warns_instead = bool(new_expected[-1]) and name in differences
        if old_error and not new_error and not warns_instead:
            mistakes.append(f"{label}: the old test expects an error, the twin does not")
        elif differs and name not in differences:
            mistakes.append(f"{label}: expects something else, and is not listed in {DIFFERENCES}")
        elif not differs and name in differences:
            mistakes.append(f"{label}: listed in {DIFFERENCES}, but expects the same")
    for list_name, names in ((NOT_CONVERTED, not_converted), (DIFFERENCES, differences)):
        for name in sorted(names - files):
            mistakes.append(f"tests-strict/{folder}/{list_name}: {name} is not in tests/{folder}/")
    return mistakes


def main(arguments):
    if any(argument in ("-h", "--help") for argument in arguments):
        print(__doc__)
        return 0
    folders = [argument.rstrip("/").removeprefix("tests-strict/").removeprefix("tests/") for argument in arguments]
    if not folders:
        folders = sorted(path.name for path in OLD.iterdir() if path.is_dir())
    mistakes = [mistake for folder in folders for mistake in check(folder)]
    for mistake in mistakes:
        print(mistake)
    return 1 if mistakes else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
