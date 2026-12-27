#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Has many clients ask examples/web_server.endo for some time, and looks for wrong answers.

Each answer has a number, which the threads of the server count together: none may be missing or come twice. Every tenth
client hangs up in the middle. Reports of ThreadSanitizer make the server end with a code of their own.
"""

import argparse
import re
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("endo", type=Path)
parser.add_argument("--seconds", type=int, default=600)
parser.add_argument("--clients", type=int, default=8)
given = parser.parse_args()

log = Path("web-server.log")
root = Path(__file__).resolve().parent.parent
with log.open("w") as errors:
    server = subprocess.Popen([given.endo.resolve(), "--unproven", root / "examples/web_server.endo", "0"],
                              stdout=subprocess.PIPE, stderr=errors, text=True)
line = server.stdout.readline()
found = re.search(r":(\d+)/", line)
if not found:
    sys.exit(f"the server did not start: {line!r} {log.read_text()[-2000:]}")
port = int(found[1])
# It tells each client that hangs up.
threading.Thread(target=lambda: [None for _ in server.stdout], daemon=True).start()


def memory() -> float:
    return int(subprocess.run(["ps", "-o", "rss=", "-p", str(server.pid)], capture_output=True, text=True).stdout or 0) / 1024


guard = threading.Lock()
numbers: set[int] = set()
wrong: list[str] = []
hung_up = 0
end = time.monotonic() + given.seconds


def client(which: int) -> None:
    global hung_up
    turn = 0
    while time.monotonic() < end and server.poll() is None and len(wrong) < 20:
        turn += 1
        path = f"/c{which}-{turn}"
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=60) as connection:
                if turn % 10 == 0:
                    connection.sendall(b"GET /half")
                    with guard:
                        hung_up += 1
                    continue
                connection.sendall(f"GET {path} HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n".encode())
                answer = b""
                while part := connection.recv(65536):
                    answer += part
        except OSError as error:
            # The system can run out of ports for a moment; that says nothing about the server.
            if error.errno in (48, 49, 98, 99):
                time.sleep(0.5)
                continue
            with guard:
                wrong.append(f"{path}: {error}")
            continue
        said = re.search(rf"Hello {re.escape(path)}, you are number (\d+)\n".encode(), answer)
        with guard:
            if said is None or int(said[1]) in numbers:
                wrong.append(f"{path}: {answer[-200:]!r}")
            else:
                numbers.add(int(said[1]))


clients = [threading.Thread(target=client, args=(which,)) for which in range(given.clients)]
for each in clients:
    each.start()
sizes = []
while any(each.is_alive() for each in clients):
    time.sleep(min(30, given.seconds / 5))
    sizes.append(round(memory()))
    print(f"{len(numbers)} answers, {hung_up} hung up, {len(wrong)} wrong, {sizes[-1]} MB", flush=True)
alive = server.poll() is None
server.terminate()
code = server.wait(timeout=60)
reports = log.read_text(errors="replace").count("WARNING: ThreadSanitizer")
missing = max(numbers, default=0) - len(numbers)
print(f"answers {len(numbers)}, missing numbers {missing}, hung up {hung_up}, wrong {len(wrong)}, reports {reports}, "
      f"memory {sizes} MB, the server ran to the end: {alive}, code {code}")
print("\n".join(wrong[:20]))
if wrong or reports or missing or not alive or not numbers:
    print(log.read_text(errors="replace")[-6000:])
    sys.exit(1)
