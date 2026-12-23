#!/usr/bin/env python3
"""Fail if the interactive shell on the engine includes something of today's shell.

`src/shell/interactive` stays when CoreVM goes, and today's `Shell` goes with CoreVM. Both are in the
library `endo-shell`, so the linker cannot tell them apart. Exit 0 = pass, 1 = fail.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

FOLDER = Path("src/shell/interactive")
INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]')
FORBIDDEN = re.compile(r"^(CoreVM/|endo-language/|shell/builtins/|shell/commands/|(.*/)?Shell\.hpp$)")


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    files = sorted(path for path in (root / FOLDER).rglob("*") if path.suffix in {".hpp", ".cpp"})
    if not files:
        print(f"no files in {FOLDER}")
        return 1
    findings = [
        f"{path.relative_to(root)}:{number}: includes {match[1]}"
        for path in files
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1)
        if (match := INCLUDE.match(line)) and FORBIDDEN.match(match[1])
    ]
    print("\n".join(findings) or f"{len(files)} files in {FOLDER} include nothing of today's shell")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
