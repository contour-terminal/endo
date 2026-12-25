"""Colours the programs of these pages as an editor does that asks the language server: by what each name means.

A hook of MkDocs, see `hooks` in mkdocs.yml. For each ```endo block it asks, whichever is there first,

1. the compiler of the playground, if the files of its build stand in `docs/assets/playground`, as they do when the site
   is published. This needs `node`, or the program that ENDO_NODE names;
2. the program that ENDO_LSP names, an `endo`, as a language server. For a look at the pages on your own computer;
3. nobody: then `pygments_endo/lexer.py` colours the block by its looks alone.

A block that starts with `# file: Name.endo` is a module that later blocks of the same page can import.
"""

import html
import importlib.util
import json
import logging
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

DOCS = Path(__file__).resolve().parent
PLAYGROUND = DOCS / "assets" / "playground"
MODULE = re.compile(r"# file: ([\w/]+)\.endo[ \t]*\n")

#: The classes for the names that a language server gives to the kinds of tokens, as in colours.mjs.
CLASSES = {
    "keyword": "k",
    "operator": "o",
    "comment": "c1",
    "string": "s",
    "number": "m",
    "variable": "n",
    "function": "nf",
    "property": "na",
    "type": "kt",
    "enumMember": "no",
    "namespace": "nn",
}
MODIFIERS = {"declaration": "endo-definition", "modification": "endo-assignment", "defaultLibrary": "endo-built-in"}

log = logging.getLogger("mkdocs.hooks.highlight")


class Compiler:
    """The compiler of the playground."""

    def __init__(self, node: str):
        self._process = subprocess.Popen(
            [node, str(PLAYGROUND / "blocks.mjs")], stdin=subprocess.PIPE, stdout=subprocess.PIPE, encoding="utf-8"
        )

    def html_of(self, source: str, modules: dict[str, str]) -> str:
        self._process.stdin.write(json.dumps({"source": source, "modules": modules}) + "\n")
        self._process.stdin.flush()
        return json.loads(self._process.stdout.readline())


class LanguageServer:
    """An `endo --lsp`."""

    def __init__(self, endo: str):
        self._process = subprocess.Popen([endo, "--lsp"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self._folder = tempfile.TemporaryDirectory()
        self._number = 0
        legend = self._ask("initialize", {"processId": None, "rootUri": None, "capabilities": {}})["capabilities"][
            "semanticTokensProvider"
        ]["legend"]
        self._kinds = [CLASSES.get(name, "n") for name in legend["tokenTypes"]]
        self._modifiers = [MODIFIERS.get(name) for name in legend["tokenModifiers"]]
        self._tell("initialized", {})

    def _send(self, message: dict) -> None:
        body = json.dumps({"jsonrpc": "2.0", **message}).encode()
        self._process.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self._process.stdin.flush()

    def _tell(self, method: str, params: dict) -> None:
        self._send({"method": method, "params": params})

    def _ask(self, method: str, params: dict) -> dict:
        self._number += 1
        self._send({"id": self._number, "method": method, "params": params})
        while True:
            size = 0
            while line := self._process.stdout.readline().strip():
                if line.lower().startswith(b"content-length:"):
                    size = int(line.split(b":")[1])
            if size == 0:
                raise EOFError("the language server has ended")
            answer = json.loads(self._process.stdout.read(size))
            if answer.get("id") == self._number and "method" not in answer:
                return answer["result"]

    def html_of(self, source: str, modules: dict[str, str]) -> str:
        # A folder for each block, so that no other block's modules are there.
        folder = Path(self._folder.name) / str(self._number)
        for name, text in modules.items():
            path = folder / f"{name}.endo"
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
        uri = (folder / "page.endo").as_uri()
        document = {"uri": uri, "languageId": "endo", "version": 1, "text": source}
        self._tell("textDocument/didOpen", {"textDocument": document})
        numbers = self._ask("textDocument/semanticTokens/full", {"textDocument": {"uri": uri}})["data"]
        self._tell("textDocument/didClose", {"textDocument": {"uri": uri}})
        return self._painted(source, numbers)

    def _painted(self, source: str, numbers: list[int]) -> str:
        # The protocol counts UTF-16 units.
        lines = [line.encode("utf-16-le") for line in source.split("\n")]
        pieces: list[list[str]] = [[] for _ in lines]
        ends = [0] * len(lines)

        def text(line: int, start: int, end: int | None = None) -> str:
            part = lines[line][2 * start : None if end is None else 2 * end]
            return html.escape(part.decode("utf-16-le"), quote=False).replace('"', "&quot;")

        line = start = 0
        for at in range(0, len(numbers), 5):
            down, right, length, kind, modifiers = numbers[at : at + 5]
            line, start = line + down, right if down else start + right
            classes = [self._kinds[kind]]
            classes += [name for bit, name in enumerate(self._modifiers) if name and modifiers >> bit & 1]
            pieces[line].append(text(line, ends[line], start))
            pieces[line].append(f'<span class="{" ".join(classes)}">{text(line, start, start + length)}</span>')
            ends[line] = start + length
        for number, _ in enumerate(lines):
            pieces[number].append(text(number, ends[number]))
        return "\n".join("".join(line) for line in pieces)


class Looks:
    """The lexer of Pygments."""

    def __init__(self):
        from pygments.formatters import HtmlFormatter

        spec = importlib.util.spec_from_file_location("endo_lexer", DOCS / "pygments_endo" / "lexer.py")
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        self._lexer = module.EndoLexer(stripnl=False)
        self._formatter = HtmlFormatter(nowrap=True)

    def html_of(self, source: str, modules: dict[str, str]) -> str:
        from pygments import highlight

        return highlight(source, self._lexer, self._formatter).rstrip("\n")


def painter():
    """Who colours the programs."""
    node = shutil.which(os.environ.get("ENDO_NODE", "node"))
    if node and (PLAYGROUND / "endo-playground.wasm").exists():
        log.info("The compiler of the playground colours the programs")
        return Compiler(node)
    if endo := os.environ.get("ENDO_LSP"):
        log.info("The language server of %s colours the programs", endo)
        return LanguageServer(endo)
    log.info("The programs are coloured by their looks alone: neither the playground nor ENDO_LSP is there")
    return Looks()


_painter = None
_modules: dict[str, str] = {}


def _block(source, language, css_class, options, md, **kwargs):
    """A ```endo block as HTML, in the form that the theme gives to all blocks."""
    global _painter
    _painter = _painter or painter()
    painted = _painter.html_of(source, _modules)
    if module := MODULE.match(source):
        _modules[module.group(1)] = source
    return f'<div class="language-endo highlight"><pre><span></span><code>{painted}\n</code></pre></div>'


def on_config(config):
    fences = config["mdx_configs"].setdefault("pymdownx.superfences", {}).setdefault("custom_fences", [])
    fences.append({"name": "endo", "class": "endo", "format": _block})
    return config


def on_page_markdown(markdown, **kwargs):
    _modules.clear()
    return markdown
