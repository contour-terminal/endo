#!/usr/bin/env python3
"""The interactive shell on Isoline works on a real terminal: a prompt, a line, Ctrl-C, Ctrl-D, a hang-up.

What the loop does in which order is tested by test-endo-interactive with an invented terminal. This runs
the program itself on a pseudo terminal, which nothing else does. It signals only what it has started.

POSIX only. Exit 0 = pass, 1 = fail, 77 = skipped (no pseudo terminal here).
"""

from __future__ import annotations

import argparse
import base64
import os
import re
import select
import signal
import struct
import subprocess
import sys
import tempfile
import time
import traceback
import urllib.parse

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
        self,
        endo: str,
        home: str,
        ignored: tuple[int, ...] = (),
        folder: str = "",
        hold: bool = False,
        blocked: tuple[int, ...] = (),
    ) -> None:
        """With @p hold it runs below a process that says on the terminal when it is stopped, as a shell in a
        shell does. The system stops no process that nobody could continue."""
        self.output = b""
        self.typed = b""  # All keys so far, for messages.
        self.requests = b""  # The end of the output, if it can be the start of a request about keys.
        self.reports: list[int] = []  # The flags of the Kitty keyboard protocol, the last ones in effect.
        self.number = os.path.join(home, "number")
        self.pid, self.terminal = pty.fork()
        if self.pid == 0:
            # Whoever runs this can ignore it, as `nohup` does, and the shell would, too.
            signal.signal(signal.SIGHUP, signal.SIG_DFL)
            for each in ignored:
                signal.signal(each, signal.SIG_IGN)
            signal.pthread_sigmask(signal.SIG_BLOCK, blocked)
            # Nothing is drawn on a terminal without a size.
            fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 100, 0, 0))
            os.chdir(folder or home)
            if hold:
                self.hold()
            environment = {"HOME": home, "PATH": "/usr/bin:/bin", "TERM": "xterm-256color", "LANG": "C.UTF-8"}
            os.execve(endo, [endo], environment)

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
        # Which reports of keys the program asks for, and that it does so no more. A sequence can come in parts.
        self.requests += chunk
        for request in re.finditer(rb"\x1b\[(?:>(\d+)|<)u", self.requests):
            if request[1] is not None:
                self.reports.append(int(request[1]))
            elif self.reports:
                self.reports.pop()
        self.requests = re.search(rb"(?:\x1b(?:\[(?:[<>]\d*)?)?)?\Z", self.requests)[0]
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
                raise AssertionError(f"after the keys {self.typed[-120:]!r}: no {mark!r} in {self.output[-600:]!r}")
            self.read()
        found, _, self.output = self.output.partition(mark)
        return found + mark

    def send(self, keys: bytes) -> None:
        self.typed += keys
        os.write(self.terminal, keys)

    def press(self, keys: bytes) -> None:
        """Sends plain keys as a terminal does that has the Kitty keyboard protocol, such as Contour: with flag 8
        in effect also Enter and text are escape codes. What is in effect is what the shell has asked for so far."""
        for key in keys:
            while select.select([self.terminal], [], [], 0)[0]:
                before = len(self.output)
                self.read(0)
                if len(self.output) == before:  # The shell has ended.
                    break
            self.send(b"\x1b[%du" % key if self.reports and self.reports[-1] & 8 else bytes([key]))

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

    # Ctrl-C leaves the line on the screen and gives an empty prompt. What was typed is nowhere else.
    # The word must not be in the path of a temporary folder, as `old` is in `/var/folders`.
    for typed in (b"echo given-up", b"", b'echo "abc\rdef'):
        shell.send(typed + b"\x03")
        # Each drawing of the line ends the prompt anew.
        shown = shell.read_until(b"^C") + shell.read_until(PROMPT)
        expect(f"Ctrl-C behind {typed!r} runs something", FINISHED in shown, False)
        shell.send(b"echo $?\r")
        shown = shell.read_until(FINISHED)
        expect(f"$? after Ctrl-C behind {typed!r}", (b"\\130\r\n" in shown, b"given-up" in shown), (True, False))
        shell.read_until(PROMPT)
    with open(os.path.join(home, ".local", "state", "endo", "history.yml"), encoding="utf-8") as file:
        kept = file.read()
    expect("the history", ("$?" in kept, "given-up" in kept, "abc" in kept), (True, False, False))

    # The first press only asks whether to leave. The second has to come within a second.
    shell.send(b"\x04")
    time.sleep(0.1)
    shell.send(b"\x04")
    expect("Ctrl-D twice", shell.has_ended(), "exit 0")
    expect("mode after the shell", termios.tcgetattr(shell.terminal)[3] & NORMAL_MODE, NORMAL_MODE)
    shell.hang_up()


def check_programs(endo: str, home: str) -> None:
    """Lines run; Ctrl-C ends a program and Ctrl-Z stops it; a hang-up ends what is stopped."""
    started = b"\x1b]133;C"  # The start of a command.
    # It waits by itself and starts nothing. macOS lets a process go on that is stopped in the middle of `exec`. And
    # some shells, such as dash, start a program with vfork(): if Ctrl-Z stops that before its `exec`, they hang in
    # vfork() without being stopped, and no shell learns of it; Ctrl-C ends them.
    waiting = b"sh -c 'echo $$ > number; echo ready; read line'"
    shell = Shell(endo, home)
    shell.read_until(PROMPT)

    def run(line: bytes, key: bytes = b"", mark: bytes = b"\\ready\r\n") -> tuple[bytes, bytes, bytes]:
        """Types a line, and a key after @p mark. Gives the output, `$?` and what stands above the prompt."""
        shell.send(line + b"\r")
        shell.read_until(started)
        if key:
            shell.read_until(mark)
            shell.send(key)
        shown = shell.read_until(FINISHED)
        code = shell.read_until(b"\x1b\\").removesuffix(b"\x1b\\")
        return shown, code, shell.read_until(PROMPT)

    run(b"let x = 5")
    shown, code, _ = run(b"x + 1")
    expect("a value of an earlier line", (b"\\6\r\n" in shown, code), (True, b"0"))
    expect("$? after Ctrl-C", run(waiting, b"\x03")[1], b"130")

    # Also right behind Enter, while the line is still read.
    expect("$? after an early Ctrl-C", run(b"sleep 60", b"\x03", b"\x1b\\")[1], b"130")

    # The key can come before the program has the terminal. It must stop neither the shell nor its next lines. The
    # first of these is a command of endo and runs in the shell itself, the second one is a program.
    for line in (b"sleep 1", b"/bin/sleep 1"):
        code = run(line, b"\x1a", b"\x1b\\")[1]
        if code not in (b"0", b"148"):
            raise AssertionError(f"$? after an early Ctrl-Z in {line!r}: {code!r}")

    _, code, news = run(waiting, b"\x1a")
    expect("$? after Ctrl-Z", (code, b"Stopped" in news), (b"148", True))
    with open(shell.number, encoding="ascii") as file:
        stopped = int(file.read())
    shell.hang_up()
    expect("the shell after a hang-up", shell.has_ended(), f"signal {int(signal.SIGHUP)}")
    end = time.monotonic() + WAIT_SECONDS
    while time.monotonic() < end:
        try:
            os.kill(stopped, 0)
        except ProcessLookupError:
            return
        time.sleep(0.05)
    os.kill(stopped, signal.SIGKILL)
    raise AssertionError("the stopped program is still there after a hang-up")


def check_blocks(endo: str, home: str) -> None:
    """A block over several lines is one command, typed or pasted: only one of its branches runs."""
    lines = [b"if 7 > 5 then", b'    println "big"', b"else", b'    println "small"']
    block = b"\r".join(lines)
    ways = {
        "typed": [line + b"\r" for line in lines],
        "pasted": [b"\x1b[200~" + block + b"\x1b[201~", b"\r"],
        "pasted into a terminal that does not say so": [block + b"\r"],
    }
    for way, keys in ways.items():
        shell = Shell(endo, home)
        shell.read_until(PROMPT)
        for key in keys:
            shell.send(key)
            time.sleep(0.1)
        shell.send(b"\r")  # An empty line ends the block.
        shell.read_until(b"\x1b]133;C")
        shown = shell.read_until(FINISHED)
        expect(f"a block that is {way}", (b"\\big\r\n" in shown, b"small\r\n" in shown), (True, False))
        shell.read_until(PROMPT)
        shell.hang_up()
        shell.has_ended()


def check_refused(endo: str, home: str) -> None:
    """What arrived together with a line that is refused does not run: it can be the rest of it."""
    shell = Shell(endo, home)
    shell.read_until(PROMPT)
    for start, end in ((b"", b""), (b"\x1b[200~", b"\x1b[201~")):
        shell.send(start + b"let = 1\rtouch wrong\rtouch also-wrong" + end + b"\r")
        shell.read_until(FINISHED)
        shell.read_until(PROMPT)
    # Typed after the message, so it runs.
    time.sleep(0.5)
    shell.send(b"touch right\r")
    shell.read_until(FINISHED)
    shell.read_until(PROMPT)
    expect("files", sorted(set(os.listdir(home)) & {"wrong", "also-wrong", "right"}), ["right"])
    shell.hang_up()
    shell.has_ended()


def check_typed_ahead(endo: str, home: str, keyboard: str) -> None:
    """What is typed while a line runs is there at the next prompt, whole: a part of it could be another command.
    A program that the line starts can read it, or drop it, as one that asks for a password does.
    @p keyboard says what the terminal sends for a key: "bytes", or "protocol" for what the shell asks for."""
    shell = Shell(endo, home)
    shell.read_until(PROMPT)
    type_keys = shell.press if keyboard == "protocol" else shell.send

    def type_slowly(keys: bytes, gap: float) -> None:
        for key in keys:
            type_keys(bytes([key]))
            end = time.monotonic() + gap
            while (left := end - time.monotonic()) > 0:
                shell.read(left)

    # The keys begin at different moments, so that some arrive while the terminal changes its mode.
    for number in range(12):
        first = (b"/bin/sleep 0.2", b"sleep 0.2", b"echo first")[number % 3]
        gap = 0.05 if number % 2 else 0.005
        word = b"whole%d" % number
        type_keys(first + b"\r")
        for _ in range(number // 3):
            shell.read(0.06)
        type_slowly(b"echo " + word + b"\r", gap)
        try:
            shell.read_until(b"\\" + word + b"\r\n")  # Behind the mark of the start.
        except AssertionError as failure:
            raise AssertionError(f"typed {gap} s a key behind {first!r}: {failure}") from failure
        shell.read_until(PROMPT)

    # Two lines, and one without its Enter.
    type_keys(b"/bin/sleep 0.5\r")
    shell.read_until(b"\x1b]133;C")
    type_keys(b"echo one\recho two\recho thr")
    shell.read_until(b"\\one\r\n")
    shell.read_until(b"\\two\r\n")
    shell.read_until(PROMPT)
    type_keys(b"ee\r")
    shell.read_until(b"\\three\r\n")
    shell.read_until(PROMPT)

    # The program drops what waits before it reads, and says when it has started.
    asking = b"import termios; termios.tcflush(0, termios.TCIFLUSH); print(\"asks\"); print(\"got \" + input())"
    type_keys(b"python3 -c '" + asking + b"'\rnever-a-command\r")
    shell.read_until(b"\\asks\r\n")
    type_keys(b"answer\r")
    shown = shell.read_until(b"\ngot answer\r\n") + shell.read_until(PROMPT)
    # Ctrl-C also ends what was typed in front of it.
    type_keys(b"sleep 30\r")
    shell.read_until(b"\x1b]133;C")
    type_keys(b"echo never-a-command\r")
    time.sleep(0.2)
    shell.send(b"\x03")
    shell.read_until(FINISHED + b"130")
    type_keys(b"echo behind\r")
    shown += shell.read_until(b"\\behind\r\n")
    expect("a line that nobody should run", b"'never-a-command'" in shown or b"\\never-a-command" in shown, False)
    shell.hang_up()
    shell.has_ended()


# A WebAssembly module that never ends: (module (func (export "_start") (loop (br 0))))
ENDLESS_MODULE = bytes.fromhex(
    "0061736d01000000" "010401600000" "03020100" "070a01065f73746172740000" "0a0901070003400c000b0b"
)


def check_wasm_jobs(endo: str, home: str) -> None:
    """A WebAssembly file is a job like every other program, although endo itself runs it."""
    program = os.path.join(home, "endless.wasm")
    with open(program, "wb") as file:
        file.write(ENDLESS_MODULE)
    os.chmod(program, 0o755)
    check_jobs(endo, home, b"./endless.wasm")
    os.remove(program)


def check_jobs(endo: str, home: str, program: bytes = b"sleep 30") -> None:
    """`&`, `jobs`, `fg` and `exit`: a job from the background gets the terminal, and Ctrl-C ends it there."""
    shell = Shell(endo, home)
    shell.read_until(PROMPT)

    def run(line: bytes) -> tuple[bytes, bytes]:
        """Types a line. Gives its output and `$?`."""
        shell.send(line + b"\r")
        shell.read_until(b"\x1b]133;C")
        shown = shell.read_until(FINISHED)
        code = shell.read_until(b"\x1b\\").removesuffix(b"\x1b\\")
        shell.read_until(PROMPT)
        return shown, code

    def bring_back() -> None:
        """Types `fg`, and waits until the job has the terminal: an earlier key would not be for the job."""
        shell.send(b"fg\r")
        shell.read_until(b"\x1b]133;C")
        end = time.monotonic() + WAIT_SECONDS
        while os.tcgetpgrp(shell.terminal) == shell.pid:
            if time.monotonic() > end:
                raise AssertionError("fg does not give the terminal to the job")
            time.sleep(0.01)

    expect("$? of a job in the background", run(program + b" &")[1], b"0")
    shown, _ = run(b"jobs")
    if b"Running" not in shown or program not in shown:
        raise AssertionError(f"no job in {shown!r}")
    bring_back()
    shell.send(b"\x1a")
    shell.read_until(FINISHED + b"148")
    shell.read_until(PROMPT)
    expect("a stopped job", b"Stopped" in run(b"jobs")[0], True)
    bring_back()
    shell.send(b"\x03")
    shell.read_until(FINISHED + b"130")
    shell.read_until(PROMPT)
    expect("no job", program in run(b"jobs")[0].partition(b"SetUserVar")[2], False)
    shell.send(b"exit 7\r")
    expect("exit 7", shell.has_ended(), "exit 7")
    shell.hang_up()


def check_leaving(endo: str, home: str) -> None:
    """Whoever leaves although a job is stopped is told so once. A second time right behind it ends the shell."""
    waiting = b"sh -c 'echo $$ > number; echo ready; read line'"
    warning = b"there are stopped jobs"
    for way in ("exit", "Ctrl-D", "first exit, then Ctrl-D", "a job in the background"):
        shell = Shell(endo, home)
        shell.read_until(PROMPT)

        def leave(key: str) -> None:
            if key == "exit":
                shell.send(b"exit 7\r")
                return
            # The first press only asks. The second has to come within a second.
            shell.send(b"\x04")
            time.sleep(0.1)
            shell.send(b"\x04")

        if way == "a job in the background":
            shell.send(b"sleep 20 &\r")
            shell.read_until(FINISHED)
            shell.read_until(PROMPT)
            leave("exit")
            expect(way, (shell.has_ended(), warning in shell.output), ("exit 7", False))
            shell.hang_up()
            continue

        shell.send(waiting + b"\r")
        shell.read_until(b"\\ready\r\n")
        shell.send(b"\x1a")
        shell.read_until(FINISHED + b"148")
        shell.read_until(PROMPT)
        first, second = ("exit", "Ctrl-D") if way.startswith("first") else (way, way)
        leave(first)
        shell.read_until(warning)
        expect(f"{way}: the job in the message", b"read line" in shell.read_until(PROMPT), True)
        # What comes between makes it the first time again.
        shell.send(b"echo $?\r")
        shown = shell.read_until(FINISHED)
        expect(f"{way}: $?", b"\\1\r\n" in shown, first == "exit")
        shell.read_until(PROMPT)
        leave(first)
        shell.read_until(warning)
        shell.read_until(PROMPT)
        leave(second)
        expect(f"{way}: the second time", shell.has_ended(), "exit 7" if second == "exit" else "exit 0")
        shell.hang_up()


def check_init(endo: str, home: str) -> None:
    """init.endo runs at the start, with a module from the user's folder. What is wrong in it is told, and the
    rest of it counts. A line can import from that folder too."""
    folder = os.path.join(home, ".config", "endo")
    files = {
        os.path.join(folder, "modules", "Mine.endo"): "let twice (n: i64): i64 = n * 2\n",
        os.path.join(folder, "modules", "Other.endo"): "let thrice (n: i64): i64 = n * 3\n",
        os.path.join(folder, "init.endo"): "import Mine\n"
        'let wrong: i64 = "x"\n'
        "let say ...words = & echo said ...words\n"
        'let export FROM_INIT = "set"\n',
    }
    for path, text in files.items():
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as file:
            file.write(text)
    shell = Shell(endo, home)
    shown = shell.read_until(PROMPT)
    for part in (b"init.endo: 1 statement did not run: line 2", b"init.endo:2:18"):
        if part not in shown:
            raise AssertionError(f"no {part!r} at the start in {shown!r}")
    for line, output in (
        (b"say it", b"said it"),
        (b"echo $FROM_INIT", b"set"),
        (b"println (Mine.twice 21)", b"42"),
        (b"import Other; println (Other.thrice 5)", b"15"),
    ):
        shell.send(line + b"\r")
        shell.read_until(b"\x1b]133;C")
        shown = shell.read_until(FINISHED)
        if b"\\" + output + b"\r\n" not in shown:
            raise AssertionError(f"{line!r} does not give {output!r}: {shown!r}")
        shell.read_until(PROMPT)
    for path in files:
        os.remove(path)
    shell.hang_up()
    shell.has_ended()


def check_whole_output(endo: str, home: str) -> None:
    """The shell's own sequences are whole if signals come while the terminal reads slowly and has no more room."""
    shell = Shell(endo, home)
    shell.read_until(PROMPT)
    # Long, as the sequences repeat it. Pasted, so it is drawn only once.
    line = b"println 7 # " + b"x" * 600
    shell.send(b"\x1b[200~" + line + b"\x1b[201~")
    shell.read_until(PROMPT)
    shell.read(0.5)
    shell.send(b"\r")
    end = time.monotonic() + WAIT_SECONDS
    while FINISHED not in shell.output and time.monotonic() < end:
        os.kill(shell.pid, signal.SIGCHLD)
        time.sleep(0.005)
        if select.select([shell.terminal], [], [], 0)[0]:
            shell.output += os.read(shell.terminal, 50)
    shown = shell.read_until(FINISHED)
    variable = b"\x1b]1337;SetUserVar=WEZTERM_PROG=" + base64.b64encode(line) + b"\x1b\\"
    expect("the variable and the output", (variable in shown, b"\\7\r\n" in shown), (True, True))
    shell.read_until(PROMPT)
    shell.hang_up()
    shell.has_ended()


def check_blocking_again(endo: str, home: str) -> None:
    """A program that leaves the terminal non-blocking, or stops while it is, takes nothing from the next prompt."""
    program = os.path.join(home, "leave")
    with open(program, "w", encoding="utf-8") as file:
        file.write(f"#!{sys.executable}\n"
                   "import fcntl, os, signal, sys\n"
                   "flags = fcntl.fcntl(1, fcntl.F_GETFL)\n"
                   "print('was', 'non-blocking' if flags & os.O_NONBLOCK else 'blocking', flush=True)\n"
                   "fcntl.fcntl(1, fcntl.F_SETFL, flags | os.O_NONBLOCK)\n"
                   "if sys.argv[1:] == ['stop']:\n"
                   "    os.kill(os.getpid(), signal.SIGSTOP)\n")
    os.chmod(program, 0o755)
    shell = Shell(endo, home)
    shell.read_until(PROMPT)
    for line in (b"./leave", b"./leave stop", b"./leave"):
        shell.send(line + b"\r")
        shown = shell.read_until(FINISHED)
        expect(f"what {line!r} finds", b"was blocking" in shown, True)
        # Its end is missing if the terminal had no room for a moment.
        shell.read_until(PROMPT)
    shell.hang_up()
    shell.has_ended()
    os.remove(program)


def check_idle_prompt(endo: str, home: str) -> None:
    """A prompt that nobody uses writes nothing, and with a clock that is on the screen one frame a second."""
    seconds = 3
    frame = b"\x1b[?2026h"  # The start of one.
    # A folder with a short path, which leaves room for the clock.
    shell = Shell(endo, home, folder="/")
    shell.read_until(PROMPT)
    for setting, least, most in (
        (b"Prompt.layout <- Prompt.Layout.SingleLine", 0, 0),  # No line for the clock.
        (b"Prompt.layout <- Prompt.Layout.TwoLine", seconds - 1, seconds + 1),
        (b"Prompt.preset <- Prompt.Preset.LambdaClean", 0, 0),
        (b"Prompt.preset <- Prompt.Preset.MinimalArrow", 0, 0),
    ):
        shell.send(setting + b"\r")
        shell.read_until(FINISHED)
        shell.read_until(PROMPT)
        # What waits for a pause in the typing comes first.
        settled = time.monotonic() + 1.5
        while time.monotonic() < settled:
            shell.read()
        shell.output = b""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            shell.read()
        redraws = shell.output.count(frame)
        if not least <= redraws <= most or (most == 0 and shell.output):
            raise AssertionError(
                f"{setting!r}: {redraws} frames and {len(shell.output)} bytes in {seconds} idle seconds"
            )
        shell.output = b""
    shell.hang_up()
    shell.has_ended()


def check_directory_config(endo: str, home: str) -> None:
    """A folder's config runs only once it is allowed, as it was then, and leaving the folder takes it back."""
    project = os.path.join(home, "project")
    config = os.path.join(project, ".local-env.endo")
    os.mkdir(project)
    text = (
        "uses env, state\n"
        "let harmless = 1\n"
        "let ls (x: str): str = x\n"
        "let say_config ...words = & echo config says ...words\n"
        'let export EDITOR = "of-config"\n'
        'let export ONLY_THERE = "there"\n'
    )
    with open(config, "w", encoding="utf-8") as file:
        file.write(text)
    shell = Shell(endo, home)
    shell.read_until(PROMPT)

    def run(line: bytes, answer: bytes = b"") -> bytes:
        """What was shown from the start of the line's command to the next prompt."""
        shell.send(line + b"\r")
        shell.read_until(b"\x1b]133;C")
        shown = b""
        if answer:
            shown = shell.read_until(b"[y/N] ")
            shell.send(answer + b"\r")
        return shown + shell.read_until(PROMPT)

    def expect_shown(what: str, shown: bytes, *parts: bytes) -> None:
        for part in parts:
            if part not in shown:
                raise AssertionError(f"{what}: no {part!r} in {shown!r}")

    def expect_state(what: str, state: bytes, code: bytes) -> None:
        """The two variables, and whether the function of the config is there."""
        expect_shown(what, run(b'echo "<$EDITOR|$ONLY_THERE>"'), b"<" + state + b">")
        shown = run(b"say_config hello")
        expect_shown(f"{what}, the function", shown, FINISHED + code)
        expect(f"{what}, the function runs", b"config says hello" in shown, code == b"0")

    run(b"export EDITOR=before")
    expect_shown("not allowed", run(b"cd project"), b"does not run until you allow it", b"dirconfig allow")
    expect_state("not allowed", b"before|", b"127")
    expect_shown("answer no", run(b"dirconfig allow", b"n"), b"nothing has changed")
    expect_state("answer no", b"before|", b"127")

    question = run(b"dirconfig allow", b"y")
    expect_shown("the question", question, b"it runs commands", b"harmless: i64", b"endo: trusted")
    places = [question.find(name) for name in (b"  EDITOR: env", b"  harmless: ")]
    expect("variables come first in the question", -1 < places[0] < places[1], True)
    places = [question.find(name) for name in (b"  ls: ", b"<- hides the command", b"  harmless: ")]
    expect("what hides a command comes first too", -1 < places[0] < places[1] < places[2], True)
    expect_state("allowed", b"of-config|there", b"0")

    run(b"cd ..")
    expect_state("left", b"before|", b"127")
    expect("nothing is said on entering", b"endo:" in run(b"cd project"), False)
    expect_state("entered again", b"of-config|there", b"0")

    run(b"cd ..")
    with open(config, "a", encoding="utf-8") as file:
        file.write("let more = 2\n")
    expect_shown("changed", run(b"cd project"), b"has changed since you allowed it")
    expect_state("changed", b"before|", b"127")
    shell.hang_up()
    shell.has_ended()
    os.remove(config)
    os.rmdir(project)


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
    os.makedirs(folder, exist_ok=True)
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
    script = 'uses console, env\nprintln (env "ENDO_SHLVL")\nprintln (length args)\n'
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
            [endo, *arguments],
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


def check_line_help(endo: str, home: str) -> None:
    """While a line is typed it has colors, and Tab completes it. The terminal is told the line as entered."""
    entered = b";cmdline_url="
    folder = os.path.join(home, "help")
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "number_one.txt"), "w", encoding="ascii") as file:
        file.write("one\n")
    os.makedirs(os.path.join(folder, ".ssh"))
    with open(os.path.join(folder, ".ssh", "config"), "w", encoding="ascii") as file:
        file.write("Host testhost\n")
    shell = Shell(endo, folder)
    shell.read_until(PROMPT)

    def color_of(line: bytes, text: bytes) -> bytes:
        """Types a line and takes it away again. Gives how its last characters are drawn."""
        shell.send(line)
        shown = shell.read_until(text)
        shell.send(b"\x15")
        return shown[: -len(text)].rpartition(b"\x1b[m")[2]

    # With the agent, a `#` on an empty line is no text, so a blank comes first.
    colors = {color_of(b"1", b"1"), color_of(b'"', b'"'), color_of(b" #", b"#")}
    expect("colors of a number, a text and a comment", len(colors), 3)

    for typed, line in (
        (b"let point = (1, 2)", b"let point = (1, 2)"),
        (b"point.fs\t", b"point.fst"),
        (b"cal --ye\t", b"cal --year"),
        (b"cat number\t", b"cat number_one.txt"),
        # A completer that Endo ships, with a module.
        (b"ssh test\t", b"ssh testhost"),
        (b'let export MY_LONG_NAME = "x"', b'let export MY_LONG_NAME = "x"'),
        (b"echo $MY_LO\t", b"echo $MY_LONG_NAME"),
        # Nothing fits: the line stays as it is.
        (b"cat nothing\t", b"cat nothing"),
    ):
        shell.send(typed + b"\r")
        shell.read_until(entered)
        shown = urllib.parse.unquote_to_bytes(shell.read_until(b"\x1b\\").removesuffix(b"\x1b\\"))
        expect(f"the line after {typed!r}", shown.rstrip(), line)
        shell.read_until(PROMPT)
    os.kill(shell.pid, signal.SIGHUP)
    expect("SIGHUP behind the lines", shell.has_ended(), f"signal {int(signal.SIGHUP)}")
    shell.hang_up()


def check_hang_up(
    endo: str, home: str, ending: str, ignored: tuple[int, ...] = (), blocked: tuple[int, ...] = ()
) -> None:
    """The terminal goes away. If SIGHUP is blocked, the shell only learns it from the end of the input, as it does
    now and then if that arrives first."""
    shell = Shell(endo, home, ignored, blocked=blocked)
    shell.read_until(PROMPT)
    shell.hang_up()
    expect("hang-up", shell.has_ended(), ending)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--endo-path", required=True, help="the program")
    endo = os.path.abspath(parser.parse_args().endo_path)
    with tempfile.TemporaryDirectory() as home:
        try:
            check_calls(endo, home)
            check_lines(endo, home)
            check_init(endo, home)
            check_directory_config(endo, home)
            check_whole_output(endo, home)
            check_blocking_again(endo, home)
            check_idle_prompt(endo, home)
            check_programs(endo, home)
            check_jobs(endo, home)
            check_wasm_jobs(endo, home)
            check_leaving(endo, home)
            check_blocks(endo, home)
            check_refused(endo, home)
            for keyboard in ("bytes", "protocol"):
                check_typed_ahead(endo, home, keyboard)
            check_deleted_folder(endo, home)
            check_stop(endo, home)
            check_start(endo, home)
            check_line_help(endo, home)
            check_hang_up(endo, home, f"signal {int(signal.SIGHUP)}")
            check_hang_up(endo, home, f"signal {int(signal.SIGHUP)}", blocked=(signal.SIGHUP,))
            check_hang_up(endo, home, "exit 0", ignored=(signal.SIGHUP,))
        except AssertionError as failure:
            places = [
                f"{frame.name}:{frame.lineno}"
                for frame in traceback.extract_tb(failure.__traceback__)
                if frame.name.startswith("check_")
            ]
            print(f"FAIL in {', '.join(places)}: {failure}")
            return 1
    print("the interactive shell works on a terminal")
    return 0


if __name__ == "__main__":
    sys.exit(main())
