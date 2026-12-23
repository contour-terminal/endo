#!/usr/bin/env python3
"""Checks the ```endo blocks of documentation pages written in the strict language.

Usage:
    python3 scripts/check-strict-doc-snippets.py [OPTIONS] [FILES...]

Without files, every page below docs/strict/ is checked. A block marked ```endo is a
script: endo-test checks it with `# mode: check`, and runs it if it can be compiled.
A block marked ```endo-prompt is typed at the prompt; it cannot be checked yet and is
counted.

A block is wrong if the checker finds an error in it or it stops with a failure. A block
with `# => value` comments must also print exactly these values, one per line; the output
of other blocks is not looked at. `--errors-only` looks at no output at all.

A block whose first line is `# file: Name.endo` is a module, as for check-doc-snippets.py:
the later blocks of the same page can import it. It is checked when one of them does.

A block behind the line `<!-- endo-no-check -->` is left out.
"""

import argparse
import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from pathlib import Path, PurePath

ROOT = Path(__file__).resolve().parent.parent
NO_CHECK = "<!-- endo-no-check -->"
EXPECTED = "# =>"
MODULE = "# file:"
SNIPPET = "snippet.endo"  # The name of each script; a module cannot have it.
FENCE = re.compile(r"^(\s*)```([\w-]*)\s*$")

#: How endo-test starts its message about a test, and what that says about a snippet.
#: A message that no row covers is a mistake.
CHECKED_ONLY = ("Skipped, but not listed",)
OUTPUT = ("The test expects nothing, but it prints", "Output mismatch")


@dataclass
class Snippet:
    page: Path
    line: int
    source: str
    modules: dict[str, str]  # The modules that the page has defined so far, by file name.

    def expected(self) -> list[str]:
        return [line.split(EXPECTED, 1)[1].strip() for line in self.source.splitlines() if EXPECTED in line]


def blocks(page: Path):
    """Yields (line of the fence, language, source, left out) of each fenced block."""
    lines = page.read_text(encoding="utf-8").splitlines()
    at = 0
    while at < len(lines):
        fence = FENCE.match(lines[at])
        if not fence:
            at += 1
            continue
        indent, language = fence.groups()
        left_out = at > 0 and lines[at - 1].strip() == NO_CHECK
        start = at + 1
        body = []
        at += 1
        while at < len(lines) and lines[at].strip() != "```":
            body.append(lines[at][len(indent) :])
            at += 1
        at += 1
        yield start, language, "\n".join(body) + "\n", left_out


def shown(page: Path) -> Path:
    page = page.resolve()
    return page.relative_to(ROOT) if page.is_relative_to(ROOT) else page


def module_of(source: str) -> tuple[str | None, str]:
    """Returns the file name and the text of a module block, or no name for another block."""
    first, _, rest = source.partition("\n")
    if not first.strip().startswith(MODULE):
        return None, source
    name = first.strip()[len(MODULE) :].strip()
    path = PurePath(name)
    if path.name != name or path.suffix not in (".endo", ".endoi") or name == SNIPPET:
        sys.exit(f"error: invalid module file name: {name!r}")
    return name, rest


def write_test(directory: Path, number: int, snippet: Snippet) -> str:
    # A directory of its own, so that it sees the modules of its page and nothing else.
    name = f"{number:04}/{SNIPPET}"
    (directory / name).parent.mkdir()
    for module, text in snippet.modules.items():
        (directory / name).parent.joinpath(module).write_text(text, encoding="utf-8")
    head = ["# mode: check"] + [f"# expect: {value}" for value in snippet.expected()]
    (directory / name).write_text("\n".join(head) + "\n\n" + snippet.source, encoding="utf-8")
    return name


def results(tap: str):
    """Yields (name, passed, skipped, message) for each test of a TAP report."""
    for entry in re.split(r"^(?=(?:not )?ok \d+ - )", tap, flags=re.MULTILINE):
        head = re.match(r"(not )?ok \d+ - (\S+)(.*)", entry)
        if not head:
            continue
        failed, name, rest = head.groups()
        message = re.search(r'message: "(.*)"\s*\n\s*\.\.\.', entry, flags=re.DOTALL)
        yield name, not failed, "# SKIP" in rest, message.group(1) if message else ""


def find_endo_test() -> Path | None:
    return next((path for path in sorted(ROOT.glob("build/*/src/endo-test/endo-test*")) if path.is_file()), None)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--endo-test", type=Path, help="path to endo-test (searched in build/ if omitted)")
    parser.add_argument("--errors-only", action="store_true", help="do not compare output with # => comments")
    parser.add_argument("files", nargs="*", type=Path, help="pages to check (default: docs/strict/**/*.md)")
    arguments = parser.parse_args()

    endo_test = arguments.endo_test.resolve() if arguments.endo_test else find_endo_test()
    if endo_test is None or not endo_test.is_file():
        sys.exit("error: could not find endo-test. Build it first or use --endo-test.")

    snippets = []
    prompt: dict[Path, int] = {}
    left_out = modules = 0
    for page in arguments.files or sorted((ROOT / "docs" / "strict").rglob("*.md")):
        defined: dict[str, str] = {}
        for line, language, source, is_left_out in blocks(page):
            module, text = module_of(source) if language == "endo" else (None, source)
            if module:
                defined[module] = text
                modules += 1
            elif language == "endo-prompt":
                prompt[page] = prompt.get(page, 0) + 1
            elif language == "endo" and is_left_out:
                left_out += 1
            elif language == "endo":
                snippets.append(Snippet(page, line, source, dict(defined)))
    if not snippets:
        sys.exit("error: no ```endo blocks found")

    with tempfile.TemporaryDirectory() as temporary:
        directory = Path(temporary)
        tests = {write_test(directory, number, snippet): snippet for number, snippet in enumerate(snippets)}
        # The snippets that write files do it in the temporary directory.
        report = subprocess.run(
            # The pattern leaves the modules out: they are no tests.
            [str(endo_test), "-d", str(directory), "-f", "tap", f"*/{SNIPPET}"],
            cwd=directory,
            capture_output=True,
            text=True,
            check=False,
        )

    ran = checked = 0
    failures = []
    seen = set()
    for name, passed, skipped, message in results(report.stdout):
        snippet = tests[name]
        seen.add(name)
        compares = not arguments.errors_only and snippet.expected()
        if skipped or message.startswith(CHECKED_ONLY):
            checked += 1
        elif passed or (message.startswith(OUTPUT) and not compares):
            ran += 1
        else:
            failures.append((snippet, message))
    failures += [(snippet, "endo-test reported no result") for name, snippet in tests.items() if name not in seen]

    for snippet, message in failures:
        print(f"{shown(snippet.page)}:{snippet.line}: {message}")
    if failures and report.stderr:
        print(report.stderr, file=sys.stderr)
    print(f"{len(snippets)} snippets: {ran} run, {checked} checked only, {len(failures)} wrong, "
          f"{left_out} left out, {modules} modules; {sum(prompt.values())} prompt blocks not checked")
    for page, count in sorted(prompt.items()):
        print(f"  {shown(page)}: {count} prompt blocks")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
