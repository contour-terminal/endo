# Highlighting of Endo

`lexer.py` highlights the documentation where nobody can say what the names mean, see `docs/highlight.py`. `editors/vscode/syntaxes/endo.tmLanguage.json` does the same in
Visual Studio Code.

`python3 docs/pygments_endo/check_highlighting.py` checks both against the words of the front end, on
`sample.endo.txt`. Run it after a change of the words of the language.
