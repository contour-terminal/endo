#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Debugs small programs with `endo --dap`, as an editor does.

The parts of the debugger have tests of their own. This is about the whole process: that a program stops with
its variables, that nothing but the protocol gets to standard output, and that no process stays behind an
editor that goes away without a word.
"""

from __future__ import annotations

import argparse
import json
import os
import queue
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

PATIENCE = 60  # Seconds for whatever has to come.

PROGRAM = """uses console, process

let total (numbers: list<i64>) (start: i64): i64 =
    let mut sum = start
    for n in numbers do
        sum <- sum + n
    sum

let first = 10
& "{python}" -c "print('from a command')"
let answer = total [3; 4] first
println $"answer {{answer}}"
"""

WAITING_PROGRAM = """uses console, process
& "{python}" -c "import os, time; print('ready', os.getpid(), flush=True); time.sleep({seconds})"
println "too late"
"""

LINES = """uses console
try
    println "one"
    println "two"
finally
    println "cleanup"
"""


class Failure(Exception):
    """What does not work."""


class Editor:
    """A client of one `endo --dap`."""

    def __init__(self, endo: str, folder: Path):
        self.errors = tempfile.TemporaryFile(dir=folder)
        self.process = subprocess.Popen(
            [endo, "--dap"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.errors
        )
        self.sent = 0
        self.arrived: queue.Queue = queue.Queue()
        self.kept: list[dict] = []
        threading.Thread(target=self._read, daemon=True).start()

    def __enter__(self) -> "Editor":
        return self

    def __exit__(self, *_) -> None:
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait()

    def _read(self) -> None:
        output = self.process.stdout
        while line := output.readline():
            if not line.startswith(b"Content-Length: "):
                self.arrived.put(Failure(f"not of the protocol: {line!r}"))
                return
            output.readline()
            self.arrived.put(json.loads(output.read(int(line.split(b":")[1]))))
        self.arrived.put(Failure("endo has gone"))

    def wait_for(self, is_wanted) -> dict:
        """The next message of a kind; others stay for later."""
        for message in self.kept:
            if is_wanted(message):
                self.kept.remove(message)
                return message
        while True:
            try:
                message = self.arrived.get(timeout=PATIENCE)
            except queue.Empty:
                raise Failure(f"nothing comes; so far: {self.kept}") from None
            if isinstance(message, Failure):
                raise message
            if is_wanted(message):
                return message
            self.kept.append(message)

    def event(self, name: str) -> dict:
        return self.wait_for(lambda message: message.get("event") == name).get("body", {})

    def ask(self, command: str, **arguments) -> dict:
        self.sent += 1
        number = self.sent
        body = json.dumps({"seq": number, "type": "request", "command": command, "arguments": arguments}).encode()
        self.process.stdin.write(b"Content-Length: %d\r\n\r\n%s" % (len(body), body))
        self.process.stdin.flush()
        answer = self.wait_for(lambda message: message.get("request_seq") == number)
        if not answer["success"]:
            raise Failure(f"{command}: {answer['message']}")
        return answer.get("body", {})

    def start(self, program: Path, lines: list[int]) -> None:
        self.ask("initialize", adapterID="endo")
        self.ask("launch", program=str(program))
        self.event("initialized")
        breakpoints = [{"line": line} for line in lines]
        self.ask("setBreakpoints", source={"path": str(program)}, breakpoints=breakpoints)
        self.ask("configurationDone")

    def variables(self) -> dict[str, dict[str, str]]:
        """What the innermost function has, by scope and name."""
        frame = self.ask("stackTrace", threadId=1)["stackFrames"][0]
        return {
            scope["name"]: {
                each["name"]: each["value"]
                for each in self.ask("variables", variablesReference=scope["variablesReference"])["variables"]
            }
            for scope in self.ask("scopes", frameId=frame["id"])["scopes"]
        }

    def expect_end(self) -> None:
        """endo ends in good order, and soon."""
        try:
            code = self.process.wait(timeout=PATIENCE)
        except subprocess.TimeoutExpired:
            raise Failure("endo stays behind") from None
        self.errors.seek(0)
        errors = self.errors.read().decode(errors="replace")
        expect("exit code and standard error of endo", (code, errors), (0, ""))


def expect(what: str, found, wanted) -> None:
    if found != wanted:
        raise Failure(f"{what}: expected {wanted!r}, but found {found!r}")


def write(folder: Path, text: str, **parts) -> Path:
    file = folder / "program.endo"
    file.write_text(text.format(python=Path(sys.executable).as_posix(), **parts), encoding="utf-8")
    return file


def stops_with_variables(endo: str, folder: Path) -> None:
    with Editor(endo, folder) as editor:
        editor.start(write(folder, PROGRAM), [6])
        expect("reason", editor.event("stopped")["reason"], "breakpoint")
        top_level = {"first": "10"}
        expect(
            "variables at the breakpoint",
            editor.variables(),
            {"Locals": {"numbers": "[3; 4]", "start": "10", "sum": "10", "n": "3"}, "Top level": top_level},
        )
        editor.ask("next", threadId=1)
        editor.event("stopped")
        editor.ask("next", threadId=1)
        editor.event("stopped")
        expect(
            "variables after the loop",
            editor.variables(),
            {"Locals": {"numbers": "[3; 4]", "start": "10", "sum": "17"}, "Top level": top_level},
        )
        editor.ask("continue", threadId=1)
        expect("exit code of the program", editor.event("exited")["exitCode"], 0)
        printed = [each["body"] for each in editor.kept if each.get("event") == "output"]
        text = "".join(each["output"] for each in printed if each["category"] == "stdout")
        expect("output of the program", text.replace("\r\n", "\n"), "from a command\nanswer 17\n")
        editor.ask("disconnect")
        editor.expect_end()


def computes_expressions(endo: str, folder: Path) -> None:
    with Editor(endo, folder) as editor:
        program = write(folder, PROGRAM)
        editor.ask("initialize", adapterID="endo")
        editor.ask("launch", program=str(program))
        editor.event("initialized")
        breakpoints = [
            {"line": 6, "logMessage": "sum {sum}, n {n}"},
            {"line": 6, "condition": "n == 4"},
            {"line": 6, "condition": "n / 0 == 1", "hitCondition": "2"},
        ]
        answer = editor.ask("setBreakpoints", source={"path": str(program)}, breakpoints=breakpoints)
        expect("breakpoints", [each["verified"] for each in answer["breakpoints"]], [True] * 3)
        editor.ask("configurationDone")

        # The condition that fails is told, and stops the program.
        stop = editor.event("stopped")
        expect("reason with the failed condition", "n / 0 == 1" in stop["text"], True)
        editor.ask("continue", threadId=1)
        editor.event("stopped")
        frame = editor.ask("stackTrace", threadId=1)["stackFrames"][0]["id"]

        def value(expression: str) -> tuple[str, str]:
            answer = editor.ask("evaluate", expression=expression, frameId=frame, context="watch")
            return answer["result"], answer["type"]

        def refusal(expression: str) -> str:
            try:
                return f"no refusal, but {value(expression)}"
            except Failure as failure:
                return str(failure).removeprefix("evaluate: ")

        expect("a variable", value("n"), ("4", "i64"))
        expect("functions", value("numbers |> map (_ * 2) |> filter (_ > n + 2)"), ("[8]", "list<i64>"))
        expect("a function of the program", value("total numbers 100"), ("107", "i64"))
        expect("a failed check", refusal("numbers[9]").startswith("check failed: "), True)
        expect("effects", refusal("println n").startswith("the expression uses console"), True)
        endless = "let mut left = 9000000000000\nfor _ in 1..9000000000000 do\n    left <- left - 1\nleft"
        expect("what takes too long", refusal(endless), "it takes too long")

        editor.ask("continue", threadId=1)
        expect("exit code of the program", editor.event("exited")["exitCode"], 0)
        printed = [each["body"] for each in editor.kept if each.get("event") == "output"]
        told = "".join(each["output"] for each in printed if each["category"] == "console")
        expect("messages", "sum 10, n 3" in told and "sum 13, n 4" in told, True)
        text = "".join(each["output"] for each in printed if each["category"] == "stdout")
        expect("output of the program", text.replace("\r\n", "\n"), "from a command\nanswer 17\n")
        editor.ask("disconnect")
        editor.expect_end()


def runs_nothing_more_after_a_stop(endo: str, folder: Path) -> None:
    with Editor(endo, folder) as editor:
        editor.start(write(folder, LINES), [4])
        editor.event("stopped")
        editor.ask("terminate")
        expect("exit code of the program", editor.event("exited")["exitCode"], 130)
        printed = [each["body"]["output"] for each in editor.kept if each.get("event") == "output"]
        expect("output of the program", "".join(printed).replace("\r\n", "\n"), "one\ncleanup\n")
        editor.ask("disconnect")
        editor.expect_end()


def ends_when_the_editor_goes(endo: str, folder: Path) -> None:
    with Editor(endo, folder) as editor:
        editor.start(write(folder, PROGRAM), [6])
        editor.event("stopped")
        editor.process.stdin.close()
        editor.expect_end()


def ends_a_command(endo: str, folder: Path, leave) -> None:
    """@p leave is what the editor does while the command runs."""
    with Editor(endo, folder) as editor:
        editor.start(write(folder, WAITING_PROGRAM, seconds=2 * PATIENCE), [])
        # Only now is it certain that the command runs.
        ready = editor.wait_for(lambda message: "ready" in message.get("body", {}).get("output", ""))
        leave(editor)
        editor.expect_end()
        if os.name == "posix":
            expect("command still there", is_running(int(ready["body"]["output"].split()[1])), False)


def is_running(process: int) -> bool:
    try:
        os.kill(process, 0)
    except ProcessLookupError:
        return False
    return True


def ends_a_command_when_the_editor_goes(endo: str, folder: Path) -> None:
    ends_a_command(endo, folder, lambda editor: editor.process.stdin.close())


def ends_a_command_when_told_by_a_signal(endo: str, folder: Path) -> None:
    """As nvim-dap does when Neovim quits. On Windows no process can be told so."""
    if os.name == "posix":
        ends_a_command(endo, folder, lambda editor: editor.process.terminate())


CHECKS = [
    stops_with_variables,
    computes_expressions,
    runs_nothing_more_after_a_stop,
    ends_when_the_editor_goes,
    ends_a_command_when_the_editor_goes,
    ends_a_command_when_told_by_a_signal,
]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--endo-path", required=True, help="the endo to check")
    endo = str(Path(parser.parse_args().endo_path).resolve())
    failures = 0
    for check in CHECKS:
        begin = time.monotonic()
        with tempfile.TemporaryDirectory() as folder:
            try:
                check(endo, Path(folder))
                result = "ok"
            except Failure as failure:
                failures += 1
                result = f"FAILED: {failure}"
        print(f"{check.__name__} ({time.monotonic() - begin:.1f} s): {result}", flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
