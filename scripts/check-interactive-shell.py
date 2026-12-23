#!/usr/bin/env python3
"""The interactive shell on Isoline works on a real terminal: a prompt, a line, Ctrl-C, Ctrl-D, a hang-up.

What the loop does in which order is tested by test-endo-interactive with an invented terminal. This runs
the program itself on a pseudo terminal, which nothing else does. It signals only what it has started.

POSIX only. Exit 0 = pass, 1 = fail, 77 = skipped (no pseudo terminal here).
"""

from __future__ import annotations

import argparse
import os
import select
import signal
import struct
import subprocess
import sys
import tempfile
import time

try:
    import fcntl
    import pty
    import termios
except ImportError:
    sys.exit(77)

PROMPT = b"\x1b]133;B"  # The end of a prompt, so the user can type.
FINISHED = b"\x1b]133;D;"  # The end of a command, with `$?`.
WAIT_SECONDS = 60.0
NORMAL_MODE = termios.ICANON | termios.ECHO | termios.ISIG


class Shell:
    """A shell on a terminal of its own, with an empty home directory."""

    def __init__(
        self, endo: str, home: str, ignored: tuple[int, ...] = (), folder: str = "", hold: bool = False
    ) -> None:
        """With @p hold it runs below a process that says on the terminal when it is stopped, as a shell in a
        shell does. The system stops no process that nobody could continue."""
        self.output = b""
        self.number = os.path.join(home, "number")
        self.pid, self.terminal = pty.fork()
        if self.pid == 0:
            for each in ignored:
                signal.signal(each, signal.SIG_IGN)
            # Nothing is drawn on a terminal without a size.
            fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 100, 0, 0))
            os.chdir(folder or home)
            if hold:
                self.hold()
            environment = {"HOME": home, "PATH": "/usr/bin:/bin", "TERM": "xterm-256color", "LANG": "C.UTF-8"}
            os.execve(endo, [endo, "--engine=isoline"], environment)

    def hold(self) -> None:
        """Goes on as the child in a process group of its own; the parent watches and ends as that does."""
        signal.signal(signal.SIGTTOU, signal.SIG_IGN)
        child = os.fork()
        if child == 0:
            os.setpgid(0, 0)
            os.tcsetpgrp(0, os.getpid())
            signal.signal(signal.SIGTTOU, signal.SIG_DFL)
            return
        with open(self.number, "w", encoding="ascii") as file:
            file.write(f"{child}\n")
        while True:
            _, status = os.waitpid(child, os.WUNTRACED)
            if not os.WIFSTOPPED(status):
                os._exit(os.WEXITSTATUS(status) if os.WIFEXITED(status) else 255)
            os.write(1, b"[stopped]")

    def held(self) -> int:
        """The process of the shell itself."""
        with open(self.number, encoding="ascii") as file:
            return int(file.read())

    def read(self, wait: float = 0.1) -> None:
        """Takes what was written, and answers what the shell asks its terminal."""
        if not select.select([self.terminal], [], [], wait)[0]:
            return
        try:
            chunk = os.read(self.terminal, 65536)
        except OSError:  # The shell has ended.
            return
        self.output += chunk
        if b"\x1b[c" in chunk:  # Who are you? A plain VT220.
            os.write(self.terminal, b"\x1b[?62;22c")
        if b"\x1b[6n" in chunk:  # Where is the cursor?
            os.write(self.terminal, b"\x1b[1;1R")

    def hang_up(self) -> None:
        os.close(self.terminal)
        self.terminal = -1

    def read_until(self, mark: bytes) -> bytes:
        """What was written up to and with @p mark."""
        end = time.monotonic() + WAIT_SECONDS
        while mark not in self.output:
            if time.monotonic() > end:
                raise AssertionError(f"no {mark!r} in {self.output[-600:]!r}")
            self.read()
        found, _, self.output = self.output.partition(mark)
        return found + mark

    def send(self, keys: bytes) -> None:
        os.write(self.terminal, keys)

    def has_ended(self) -> str:
        """How the shell ended; it is killed if it does not."""
        end = time.monotonic() + WAIT_SECONDS
        while time.monotonic() < end:
            done, status = os.waitpid(self.pid, os.WNOHANG)
            if done:
                return f"signal {os.WTERMSIG(status)}" if os.WIFSIGNALED(status) else f"exit {os.WEXITSTATUS(status)}"
            if self.terminal != -1:
                self.read()  # The shell waits until its last output is read.
            time.sleep(0.05)
        os.kill(self.pid, signal.SIGKILL)
        os.waitpid(self.pid, 0)
        return "not at all"


def expect(what: str, actual: object, expected: object) -> None:
    if actual != expected:
        raise AssertionError(f"{what}: {actual!r} instead of {expected!r}")


def check_lines(endo: str, home: str) -> None:
    shell = Shell(endo, home)
    shell.read_until(PROMPT)
    expect("mode at the prompt", termios.tcgetattr(shell.terminal)[3] & NORMAL_MODE, 0)

    # Wrong in every version of the language.
    shell.send(b"let = 1\r")
    shown = shell.read_until(FINISHED)
    if b"error: " not in shown or b"stdin:1:" not in shown:
        raise AssertionError(f"no mistake in {shown!r}")
    shell.read_until(PROMPT)

    # At the prompt it is a key, which ends nothing.
    shell.send(b"let\x03 = 2\r")
    shell.read_until(FINISHED)
    shell.read_until(PROMPT)

    # The first press only asks whether to leave. The second has to come within a second.
    shell.send(b"\x04")
    time.sleep(0.1)
    shell.send(b"\x04")
    expect("Ctrl-D twice", shell.has_ended(), "exit 0")
    expect("mode after the shell", termios.tcgetattr(shell.terminal)[3] & NORMAL_MODE, NORMAL_MODE)
    shell.hang_up()


def check_deleted_folder(endo: str, home: str) -> None:
    """Somebody deletes the working directory: the shell goes on."""
    folder = os.path.join(home, "folder")
    os.mkdir(folder)
    shell = Shell(endo, home, folder=folder)
    shell.read_until(PROMPT)
    os.rmdir(folder)
    shell.send(b"let = 1\r")
    shell.read_until(FINISHED)
    shell.read_until(PROMPT)
    shell.send(b"\x04")
    time.sleep(0.1)
    shell.send(b"\x04")
    expect("Ctrl-D in a deleted folder", shell.has_ended(), "exit 0")
    shell.hang_up()


def check_stop(endo: str, home: str) -> None:
    """Ctrl-Z in another shell stops this one at the prompt, and it goes on there."""
    shell = Shell(endo, home, hold=True)
    shell.read_until(PROMPT)
    os.kill(shell.held(), signal.SIGTSTP)
    shell.read_until(b"[stopped]")
    os.kill(shell.held(), signal.SIGCONT)
    shell.read_until(PROMPT)
    shell.send(b"\x04")
    time.sleep(0.1)
    shell.send(b"\x04")
    expect("Ctrl-D after a stop", shell.has_ended(), "exit 0")
    shell.hang_up()


def check_start(endo: str, home: str) -> None:
    """A faulty init.endo is told and keeps nobody from the prompt; a SIGHUP ends a shell that waits there."""
    folder = os.path.join(home, ".config", "endo")
    os.makedirs(folder)
    path = os.path.join(folder, "init.endo")
    with open(path, "w", encoding="utf-8") as file:
        file.write("let = 1\n")
    shell = Shell(endo, home)
    shown = shell.read_until(PROMPT)
    os.remove(path)
    if b"init.endo:1:" not in shown:
        raise AssertionError(f"no mistake of init.endo in {shown!r}")
    os.kill(shell.pid, signal.SIGHUP)
    expect("SIGHUP at the prompt", shell.has_ended(), f"signal {int(signal.SIGHUP)}")
    shell.hang_up()


def check_calls(endo: str, home: str) -> None:
    """How else the shell can be started: with a text, or with a script on standard input."""
    environment = {"HOME": home, "PATH": "/usr/bin:/bin", "LANG": "C.UTF-8", "ENDO_SHLVL": "4"}
    script = 'println (env "ENDO_SHLVL")\nprintln (length args)\n'
    hint = "endo -c"
    for arguments, given, code, expected in (
        (["-c", "let = 1"], "", 1, "stdin:1:"),
        (["-lc", "let = 1"], "", 1, "stdin:1:"),
        (["-l", "--login", "-i", "-c", "let = 1"], "", 1, "stdin:1:"),
        ([], "", 0, ""),
        ([], "ls -la\n", 1, hint),
        ([], script, 0, 'Some "5"\n0\n'),
        (["--check", "never.endo"], "", 1, "--check"),
        (["-x"], "", 1, "Unknown option"),
    ):
        result = subprocess.run(
            [endo, "--engine=isoline", *arguments],
            input=given,
            capture_output=True,
            text=True,
            env=environment,
            cwd=home,
            timeout=WAIT_SECONDS,
            check=False,
        )
        shown = result.stdout + result.stderr
        if result.returncode != code or expected not in shown or (hint in shown) != (expected == hint):
            raise AssertionError(f"{arguments} with {given!r}: {result.returncode}, {shown!r}")


def check_hang_up(endo: str, home: str, ignored: tuple[int, ...], ending: str) -> None:
    shell = Shell(endo, home, ignored)
    shell.read_until(PROMPT)
    shell.hang_up()
    expect("hang-up", shell.has_ended(), ending)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--endo-path", required=True, help="the program, built with ENDO_ISOLINE_SHELL")
    endo = os.path.abspath(parser.parse_args().endo_path)
    with tempfile.TemporaryDirectory() as home:
        try:
            check_calls(endo, home)
            check_lines(endo, home)
            check_deleted_folder(endo, home)
            check_stop(endo, home)
            check_start(endo, home)
            check_hang_up(endo, home, (), f"signal {int(signal.SIGHUP)}")
            check_hang_up(endo, home, (signal.SIGHUP,), "exit 0")
        except AssertionError as failure:
            print(f"FAIL: {failure}")
            return 1
    print("the interactive shell works on a terminal")
    return 0


if __name__ == "__main__":
    sys.exit(main())
