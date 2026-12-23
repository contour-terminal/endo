#!/usr/bin/env python3
"""Checks that both highlighters know every word of the strict front end.

The words, number types, effects and units are read from the C++ sources, so that a
new one is noticed. Needs only Pygments. Run it from anywhere:

    python3 docs/pygments_endo/check_highlighting.py

After the switch, when the strict files have taken the names of today's ones, pass them:

    python3 docs/pygments_endo/check_highlighting.py --grammar \\
        editors/vscode/syntaxes/endo.tmLanguage.json --lexer lexer:EndoLexer
"""

import argparse
import importlib
import json
import re
import sys
from pathlib import Path

from pygments.token import Comment, Error, Keyword, Name, Number, String

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent


def table(source: str, start: str, item: str) -> list[str]:
    """Returns what `item` captures in the initializer that follows `start` in a source file."""
    text = (ROOT / source).read_text(encoding="utf-8")
    at = text.index(start)
    found = re.findall(item, text[at : text.index("};" if "= std::array" in start else ");", at)])
    if not found:
        raise SystemExit(f"nothing found behind '{start}' in {source}")
    return found


def spans_of_grammar(grammar: dict, text: str):
    """Yields (start, end, scope) of every match of every `match` and `begin` pattern of a TextMate grammar.

    This is no TextMate tokenizer: it shows that a pattern of the right scope matches the
    word where the sample has it, not which pattern wins there.
    """

    def walk(node):
        if isinstance(node, dict):
            if "match" in node:
                yield node["match"], node.get("name"), node.get("captures", {})
            if "begin" in node:
                yield node["begin"], None, node.get("beginCaptures", {})
            for value in node.values():
                yield from walk(value)
        elif isinstance(node, list):
            for value in node:
                yield from walk(value)

    for pattern, scope, captures in walk(grammar):
        # Python has no \G; without it a pattern matches in more places, which does no harm here.
        for found in re.finditer(pattern.replace(r"\G", ""), text, re.MULTILINE):
            if scope:
                yield *found.span(), scope
            for group, capture in captures.items():
                if found.group(int(group)) is not None:
                    yield *found.span(int(group)), capture["name"]


def main() -> int:
    options = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    options.add_argument("--lexer", default="lexer_strict:EndoStrictLexer")
    options.add_argument("--grammar", default="editors/vscode/syntaxes/endo-strict.tmLanguage.json")
    arguments = options.parse_args()

    sys.path.insert(0, str(HERE))
    module, name = arguments.lexer.split(":")
    lexer = getattr(importlib.import_module(module), name)(stripnl=False, ensurenl=False)
    grammar = json.loads((ROOT / arguments.grammar).read_text(encoding="utf-8"))
    sample = (HERE / "strict-sample.endo.txt").read_text(encoding="utf-8")

    keywords = table("src/frontend/syntax/TokenCursor.cpp", "constexpr auto Words = std::array", r'\.text = "(\w+)"')
    types = table("src/frontend/check/NameTable.cpp", "constexpr auto NumberTypes", r'"(\w+)"')
    effects = table("src/frontend/catalogue/Catalogue.cpp", "constexpr auto Effects", r'"([\w.]+)"')
    units = table("src/frontend/syntax/Syntax.hpp", "constexpr auto UnitInfos = std::array", r'\.name = "(\w+)"')

    tokens = list(lexer.get_tokens_unprocessed(sample))
    scopes = list(spans_of_grammar(grammar, sample))
    # Where the sample is code: not in a comment, a string or a word of a command.
    code = [(at, at + len(value)) for at, kind, value in tokens if kind not in Comment and kind not in String]

    failures = [f"lexer error at offset {at}: {value!r}" for at, kind, value in tokens if kind is Error]

    def check(what, word, pattern, wanted_token, wanted_scopes):
        places = [m.span() for m in re.finditer(pattern, sample) if any(a <= m.start() < b for a, b in code)]
        if not places:
            failures.append(f"{what} '{word}' is not in the sample")
            return
        if not any(at == a and at + len(value) == b and kind in wanted_token
                   for a, b in places for at, kind, value in tokens):
            failures.append(f"{what} '{word}' is not coloured by the Pygments lexer")
        if not any(a == start and b == end and scope.startswith(wanted_scopes)
                   for a, b in places for start, end, scope in scopes):
            failures.append(f"{what} '{word}' is not matched by the VS Code grammar")

    whole = r"(?<![\w.']){}(?![\w'])"
    for word in keywords:
        check("keyword", word, whole.format(word), Keyword, ("keyword.", "storage.", "constant.language."))
    for word in types:
        check("type", word, whole.format(word), Keyword.Type, ("support.type.",))
    for word in effects:
        check("effect", word, whole.format(re.escape(word)), Name.Decorator, ("support.constant.effect.",))
    for word in units:
        found = re.search(rf"(?<![\w.])[0-9]+{word}(?![\w])", sample)
        if found:
            check("unit", word, re.escape(found.group()), Number, ("constant.numeric.",))

    for failure in failures:
        print(failure)
    print(f"{len(keywords)} keywords, {len(types)} number types, {len(effects)} effects: "
          f"{len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
