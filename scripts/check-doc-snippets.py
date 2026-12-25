#!/usr/bin/env python3
"""Checks the ```endo code blocks of the documentation.

Usage:
    python3 scripts/check-doc-snippets.py [OPTIONS] [FILES...]

Without files, README.md and every page below docs/ are checked, apart from those in NOT_CHECKED.

A block marked ```endo is a file: `endo check` has to find no error in it. A block with `# => value`
comments is run as well, and has to end without a failure and print exactly these values, one per line.
A program that the checker accepts and that cannot be run yet, such as one with `requires`, counts as
checked only. A block marked ```endo-prompt is typed at the prompt; it is counted, not checked.

A block whose first line is `# file: Name.endo` is a module: the later blocks of the same page can import
it. A block behind the line `<!-- endo-no-check -->` is left out.

A block behind a line such as `<!-- tests/docs/patterns.endo -->` shows that file, which a test runs. Here it has to be
proven, since `endo FILE` runs nothing else, unless it says `without proof`.
"""

import argparse
import concurrent.futures
import os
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
SNIPPET = "snippet.endo"  # The name of each file that is checked; a module cannot have it.
SHOWN_FILE = re.compile(r"^<!-- (tests/\S+\.endo) -->$", re.MULTILINE)
UNPROVEN = "\nwithout proof\n"
MISTAKE = "\n# expect-error"  # In the head of a test that shows a mistake.
FENCE = re.compile(r"^(\s*)```([\w-]*)\s*$")
NOT_SUPPORTED = "not supported yet"
TIMEOUT = 180  # Seconds for one call of endo.

#: The pages that are not checked, by their path or that of their folder, and why. A page that describes what
#: endo does no longer keeps a note that says so. An entry that names nothing is an error.
NOT_CHECKED = {
    "docs/superpowers": "plans and designs, not documentation",
    "docs/agent": "the AI features are not available with the new language",
    "docs/language/interoperability.md": "old language, not rewritten yet",
    "docs/roadmap/structured-data.md": "shows what is planned",
}

#: Blocks under these names are checked too: GitHub colors a README only for languages that it knows.
MORE_LANGUAGES = {"README.md": ("fsharp",)}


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
        before = next((line.strip() for line in reversed(lines[:at]) if line.strip()), "")
        start = at + 1
        body = []
        at += 1
        while at < len(lines) and lines[at].strip() != "```":
            body.append(lines[at][len(indent) :])
            at += 1
        at += 1
        yield start, language, "\n".join(body) + "\n", before == NO_CHECK


def module_of(source: str) -> tuple[str | None, str]:
    """Returns the file name and the text of a module block, or no name for another block."""
    first, _, rest = source.partition("\n")
    if not first.strip().startswith(MODULE):
        return None, source
    name = first.strip()[len(MODULE) :].strip()
    path = PurePath(name)
    if path.name != name or path.suffix != ".endo" or name == SNIPPET:
        sys.exit(f"error: invalid module file name: {name!r}")
    return name, rest


def shown(page: Path) -> str:
    page = page.resolve()
    return (page.relative_to(ROOT) if page.is_relative_to(ROOT) else page).as_posix()


def is_listed(page: str) -> bool:
    return any(page == entry or page.startswith(entry + "/") for entry in NOT_CHECKED)


def all_pages() -> list[Path]:
    stale = [entry for entry in NOT_CHECKED if not (ROOT / entry).exists()]
    if stale:
        sys.exit(f"error: NOT_CHECKED names what is not there: {', '.join(stale)}")
    pages = [ROOT / "README.md", *sorted((ROOT / "docs").rglob("*.md"))]
    return [page for page in pages if page.is_file() and not is_listed(shown(page))]


def call(command: list[str], folder: Path) -> subprocess.CompletedProcess | None:
    """Runs endo in a folder; None if it takes too long."""
    try:
        return subprocess.run(command, cwd=folder, capture_output=True, text=True, encoding="utf-8",
                              errors="replace", stdin=subprocess.DEVNULL, timeout=TIMEOUT, check=False)
    except subprocess.TimeoutExpired:
        return None


def try_snippet(snippet: Snippet, endo: Path, run_arguments: list[str]) -> tuple[str, str]:
    """Checks a snippet, and runs it if it says what it prints. Returns what came of it, `run`, `checked` or
    `wrong`, and for the last why."""
    with tempfile.TemporaryDirectory(prefix="endo-doc-") as temporary:
        # A folder of its own: it sees the modules of its page, and what it writes stays in it.
        folder = Path(temporary)
        for module, text in snippet.modules.items():
            (folder / module).write_text(text, encoding="utf-8")
        (folder / SNIPPET).write_text(snippet.source, encoding="utf-8")

        checked = call([str(endo), "check", SNIPPET], folder)
        if checked is None or checked.returncode != 0:
            return "wrong", "timeout" if checked is None else checked.stderr.strip()
        expected = snippet.expected()
        if not expected:
            return "checked", ""

        ran = call([str(endo), *run_arguments, SNIPPET], folder)
        if ran is None:
            return "wrong", "timeout"
        if ran.returncode != 0:
            if NOT_SUPPORTED in ran.stderr:
                return "checked", ""
            return "wrong", f"exit code {ran.returncode}\n{ran.stderr.strip()}"
        printed = [line.rstrip() for line in ran.stdout.rstrip("\n").splitlines()]
        if printed != expected:
            return "wrong", "output mismatch\nexpected: {}\nprinted:  {}".format(expected, printed)
        return "run", ""


def shown_files(pages: list[Path]) -> list[Path]:
    """The files that the pages show and that have to be proven, each once."""
    names = {name for page in pages for name in SHOWN_FILE.findall(page.read_text(encoding="utf-8"))}
    files = [ROOT / name for name in sorted(names)]
    texts = [file.read_text(encoding="utf-8") if file.is_file() else "" for file in files]
    return [file for file, text in zip(files, texts) if UNPROVEN not in text and MISTAKE not in text]


def why_not_proven(file: Path, endo: Path) -> str:
    """Returns why a file would not run; empty if it does."""
    checked = call([str(endo), "check", "--prove", str(file)], ROOT)
    if checked is None:
        return "timeout"
    return "" if checked.returncode == 0 else checked.stderr.strip() or f"exit code {checked.returncode}"


def find_endo() -> Path | None:
    name = "endo.exe" if os.name == "nt" else "endo"
    return next((path for path in sorted(ROOT.glob(f"build/*/src/shell/{name}")) if path.is_file()), None)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--endo-path", type=Path, help="path to endo (searched in build/ if omitted)")
    parser.add_argument("--run-argument", action="append", default=[],
                        help="given to endo in front of the file when a block is run; can be repeated")
    parser.add_argument("-v", "--verbose", action="store_true", help="show every block")
    parser.add_argument("--allow-failures", action="store_true", help="exit with 0 even if blocks are wrong")
    parser.add_argument("files", nargs="*", type=Path, help="pages to check (default: see above)")
    arguments = parser.parse_args()

    endo = arguments.endo_path.resolve() if arguments.endo_path else find_endo()
    if endo is None or not endo.is_file():
        sys.exit("error: could not find endo. Build it first or use --endo-path.")

    snippets = []
    prompt = left_out = modules = 0
    pages = arguments.files or all_pages()
    for page in pages:
        defined: dict[str, str] = {}
        more = MORE_LANGUAGES.get(page.name, ())
        for line, language, source, is_left_out in blocks(page):
            if language == "endo-prompt":
                prompt += 1
                continue
            if language != "endo" and language not in more:
                continue
            module, text = module_of(source)
            if module:
                defined[module] = text
                modules += 1
            elif is_left_out:
                left_out += 1
            else:
                snippets.append(Snippet(page, line, source, dict(defined)))
    if not snippets and not arguments.files:
        sys.exit("error: no ```endo blocks found")

    counts = {"run": 0, "checked": 0, "wrong": 0}
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count()) as pool:
        results = pool.map(lambda snippet: try_snippet(snippet, endo, arguments.run_argument), snippets)
        for snippet, (result, why) in zip(snippets, results):
            counts[result] += 1
            if result == "wrong":
                print(f"{shown(snippet.page)}:{snippet.line}: " + why.replace("\n", "\n    "))
            elif arguments.verbose:
                print(f"{shown(snippet.page)}:{snippet.line}: {result}")

        samples = shown_files(pages)
        for sample, why in zip(samples, pool.map(lambda sample: why_not_proven(sample, endo), samples)):
            if why:
                counts["wrong"] += 1
                print(f"{shown(sample)}: " + why.replace("\n", "\n    "))

    print(f"{len(samples)} files that pages show; {len(snippets)} snippets: {counts['run']} run, {counts['checked']} checked only, "
          f"{counts['wrong']} wrong, {left_out} left out, {modules} modules; {prompt} prompt blocks not checked")
    return 1 if counts["wrong"] and not arguments.allow_failures else 0


if __name__ == "__main__":
    sys.exit(main())
