#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Fetches the Z3 that `endo check --prove` and the tests of the verifier use.

    python3 scripts/fetch-z3.py FOLDER

It downloads the file for this system from Z3's release page, compares it with the digest below, and unpacks only the
program, and its licence if it is there, into FOLDER. The last line that it prints is the path of the program. If that is there already,
nothing is downloaded.
"""

import hashlib
import io
import platform
import sys
import urllib.request
import zipfile
from pathlib import Path

VERSION = "5.5.0"
PAGE = f"https://github.com/Z3Prover/z3/releases/download/z3-{VERSION}"

# The system and machine, the file, its SHA-256 as the release page tells it, and the program in it. For Linux, the
# plain archive needs a newer glibc than our packages do; the one for Python has the same program for older ones.
FILES = [
    ("Linux", "x86_64", f"z3_solver-{VERSION}.0-py3-none-manylinux_2_27_x86_64.whl",
     "fd14a8733748c4e5a6f8aa458ab592753436c97ee0900a17bcfd6f618bc7d060", "/z3"),
    ("Linux", "aarch64", f"z3_solver-{VERSION}.0-py3-none-manylinux_2_38_aarch64.whl",
     "c5b8e9128dc835a341ab603541e8439af2c8643ee90900f77dc37e8edd6442f4", "/z3"),
    ("Darwin", "arm64", f"z3-{VERSION}-arm64-osx-13.3.zip",
     "ee0afc8a316653cf3b81a6aeb715d69fe910b761465d2e9f0d8d42de2e6bc44b", "/bin/z3"),
    ("Darwin", "x86_64", f"z3-{VERSION}-x64-osx-13.3.zip",
     "20039fc7c6d9298da5deca1bee8d2f38a5ab820080fbaa9b3df02875f2c286f1", "/bin/z3"),
    ("Windows", "AMD64", f"z3-{VERSION}-x64-win.zip",
     "973a2821a7df4e4f2df78ca689f8380cad98a7a119f4449f80aa141d6001ee5a", "/bin/z3.exe"),
]


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    here = (platform.system(), platform.machine())
    row = next((row for row in FILES if row[:2] == here), None)
    if row is None:
        print(f"fetch-z3: there is no file for {here[0]} on {here[1]}", file=sys.stderr)
        return 1
    _, _, name, digest, program = row
    folder = Path(sys.argv[1]) / f"z3-{VERSION}"
    target = folder / Path(program).name
    if not target.exists():
        with urllib.request.urlopen(f"{PAGE}/{name}", timeout=120) as answer:
            data = answer.read()
        found = hashlib.sha256(data).hexdigest()
        if found != digest:
            print(f"fetch-z3: {name} has the digest {found}, and not {digest}", file=sys.stderr)
            return 1
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            inside = [each for each in archive.namelist() if each.endswith(program)]
            if len(inside) != 1:
                print(f"fetch-z3: {name} has {len(inside)} files that end with {program}", file=sys.stderr)
                return 1
            folder.mkdir(parents=True, exist_ok=True)
            for each in archive.namelist():
                if Path(each).name.upper().startswith("LICENSE"):
                    (folder / "LICENSE.txt").write_bytes(archive.read(each))
            # A half written program must not be taken for a whole one.
            partial = folder / (target.name + ".new")
            partial.write_bytes(archive.read(inside[0]))
            partial.chmod(0o755)
            partial.replace(target)
    print(target.resolve().as_posix())
    return 0


if __name__ == "__main__":
    sys.exit(main())
