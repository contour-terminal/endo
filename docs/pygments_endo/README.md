# Highlighting of Endo

Until the switch to the strict language there are two sets of files.

| Today's language | Strict language |
|---|---|
| `docs/pygments_endo/lexer.py` (`endo`) | `docs/pygments_endo/lexer_strict.py` (`endo-strict`) |
| `editors/vscode/syntaxes/endo.tmLanguage.json` | `editors/vscode/syntaxes/endo-strict.tmLanguage.json` |
| `editors/vscode/snippets/endo.json` | `editors/vscode/snippets/endo-strict.json` |

`python3 docs/pygments_endo/check_highlighting.py` checks the strict ones against the words
of the front end, on `strict-sample.endo.txt`.

## At the switch

```bash
git mv -f editors/vscode/syntaxes/endo-strict.tmLanguage.json editors/vscode/syntaxes/endo.tmLanguage.json
git mv -f editors/vscode/snippets/endo-strict.json editors/vscode/snippets/endo.json
git mv -f docs/pygments_endo/lexer_strict.py docs/pygments_endo/lexer.py
```

Then, in `lexer.py`, rename the class to `EndoLexer`, its `aliases` to `["endo"]` and `filenames`
to `["*.endo"]`; move `EndoPromptLexer` along; remove the `endo-strict` entry point from
`setup.py` and point `endo-prompt` at `pygments_endo.lexer:EndoPromptLexer`; and change the defaults of
`--lexer` and `--grammar` in `check_highlighting.py`. Fences that say `endo-strict` become `endo`.
