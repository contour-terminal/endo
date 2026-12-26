"""
Pygments lexer for the Endo language.

The words of the language are the table ``Words`` in
``src/frontend/syntax/TokenCursor.cpp``; ``check_highlighting.py`` compares the two.
"""

from pygments.lexer import RegexLexer, bygroups, include, words
from pygments.lexers.special import TextLexer
from pygments.token import Comment, Keyword, Name, Number, Operator, Punctuation, String, Text, Whitespace


def _word(*names):
    """A pattern for one of the words, not as a part of a longer name."""
    return words(names, prefix=r"(?<![\w'])", suffix=r"(?![\w'])")


_EFFECTS = r"(?:console|fs\.read|fs\.write|net|process|env|clock|random|state|diverge|gc|threads|shared|none)(?![\w.])"

#: What can stand behind a word that introduces a condition, on its line or the next.
_OPERAND = r"(?=[ \t]+[\w(\"'$\[!-]|[ \t]*$)"


class EndoLexer(RegexLexer):
    """Pygments lexer for the Endo language."""

    name = "Endo"
    aliases = ["endo"]
    filenames = ["*.endo"]

    tokens = {
        "root": [
            # Words that are keywords only where a line starts: the accessors of a property.
            (r"^([ \t]+)(get|set)(?=[ \t]*(?:\(|[a-z_]\w*[ \t]*=))", bygroups(Whitespace, Keyword)),
            include("trivia"),
            (r'\$"', String.Interpol, "fstring"),
            (r'"', String.Double, "dqstring"),
            # A type variable or value parameter, as in 'a: no quote closes it further on in the line.
            (r"'[a-z_]\w*(?![\w'])(?![^'\n]*'(?![a-z_]))", Name.Variable),
            (r"'[^'\n]*'", String.Single),

            include("numbers"),

            # Commands
            (r"(?<![&\d])&(?![&>])", Operator, "command"),

            # A field may be called like a keyword.
            (r"(\??\.)(?!\.)([a-zA-Z_][\w]*)", bygroups(Punctuation, Name.Attribute)),

            # Contextual words: names unless the grammar looks for them.
            (r"(?<![\w'])(uses)([ \t]+)(?=" + _EFFECTS + ")", bygroups(Keyword, Whitespace), "effects"),
            (r"(?<![\w'])(requires|ensures|decreases|invariant)(?![\w'])" + _OPERAND, Keyword),
            (r"(?<![\w'])(assert|assume)(?![\w'])" + _OPERAND, Keyword),
            (r"(?<![\w'])because(?=[ \t]+\$?[\"'])", Keyword),
            (r"(?<![\w'])(import|open|module)(?=[ \t]+[A-Z])", Keyword.Namespace),
            (r"(?<![\w'])(?:gc|own)(?=[ \t]+type(?![\w']))", Keyword.Declaration),
            (r"(?<![\w'])where(?![\w'])(?=[ \t]+[^=\s])", Keyword),
            (r"(?<![\w'])(with|and)([ \t]+)(get|set)(?=[ \t]*(?:\(|[a-z_]\w*[ \t]*[=:]))",
             bygroups(Keyword, Whitespace, Keyword)),
            (r"(?<![\w'])let(?![\w'])", Keyword.Declaration, "modifiers"),
            (_word("unreachable"), Keyword),

            # Reserved words
            (_word("mut", "rec", "type", "fun", "use", "manual", "passthrough"), Keyword.Declaration),
            (_word("if", "then", "elif", "else", "match", "with", "when", "for", "in", "do", "while",
                   "break", "continue", "return", "try", "finally", "yield", "lazy", "seq"), Keyword),
            (_word("and", "as", "of"), Keyword),
            (_word("true", "false"), Keyword.Constant),

            # Types
            (_word("i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "f32", "f64", "bigint",
                   "str", "bool", "unit", "list", "option", "Size", "TimeSpan", "DateTime"), Keyword.Type),
            (r"(?<![\w'])result(?=<)", Keyword.Type),
            (_word("result", "self", "args"), Name.Builtin.Pseudo),

            (_word("Some", "None", "Ok", "Error"), Name.Builtin),
            (_word("print", "println", "map", "filter", "fold", "head", "tail", "length", "sort", "sortBy",
                   "reverse", "zip", "flatten", "take", "drop", "find", "exists", "forall", "reduce",
                   "distinct", "append", "range", "repeat", "split", "ignore", "force", "ref", "env",
                   "exec", "exit", "toText", "parseI64", "byte_length", "codepoint_length",
                   "grapheme_length", "checkedAdd", "checkedSub", "checkedMul", "checkedDiv", "checkedMod",
                   "checkedSum", "wrappingAdd", "wrappingSub", "wrappingMul", "saturatingAdd",
                   "saturatingSub", "saturatingMul", "shiftLeft", "shiftRight", "tryU8"), Name.Builtin),

            (r"[A-Z]\w*", Name.Class),
            (r"[a-zA-Z_]\w*", Name),

            (r"\.\.\.", Operator),
            (r"\|>|>>|<<|::|->|<-|\.\.|\*\*|==|!=|>=|<=|&&|\|\||\?\|", Operator),
            (r"[|+\-*/%<>=?!@^]", Operator),
            (r"[(){}\[\];,.:]", Punctuation),
            (r".", Text),
        ],

        # The words between "let" and the name.
        "modifiers": [
            (r"[ \t]+", Whitespace),
            (r"(?:private|export|global|mutable|mut|rec|use|manual|passthrough)(?![\w'])", Keyword.Declaration),
            (r"", Text, "#pop"),
        ],
        "trivia": [
            (r"\n", Whitespace),
            (r"[ \t\r]+", Whitespace),
            (r"//[^\n]*", Comment.Single),
            (r"#[^\n]*", Comment.Single),
            (r"\(\*", Comment.Multiline, "comment"),
        ],
        "comment": [
            (r"[^(*)]+", Comment.Multiline),
            (r"\(\*", Comment.Multiline, "#push"),
            (r"\*\)", Comment.Multiline, "#pop"),
            (r"[(*)]", Comment.Multiline),
        ],

        "numbers": [
            # A size or time literal: the unit touches the number.
            (r"(?<![\w.])(?:[0-9]+(?:\.[0-9]+)?)(?:TB|GB|MB|KB|B|ms|min|s|h)(?![\w])", Number),
            (r"0[xX][0-9a-fA-F]+", Number.Hex),
            (r"0[oO][0-7]+", Number.Oct),
            (r"0[bB][01]+", Number.Bin),
            (r"[0-9]+\.[0-9]+(?:[eE][+-]?[0-9]+)?", Number.Float),
            (r"[0-9]+[eE][+-]?[0-9]+", Number.Float),
            (r"[0-9]+", Number.Integer),
        ],

        "effects": [
            # The level of a lock.
            (r"(?<=shared)([ \t]+)([0-9]+)(?![\w.])", bygroups(Whitespace, Number.Integer)),
            (_EFFECTS, Name.Decorator),
            (r"([ \t]*)(,)([ \t]*)", bygroups(Whitespace, Punctuation, Whitespace)),
            (r"", Text, "#pop"),
        ],

        # Behind a "&": the name of a program, or first the block of environment variables.
        "command": [
            (r"[ \t]+", Whitespace),
            (r"\{(?=[ \t]*[A-Za-z_]\w*[ \t]*=)", Punctuation, "environment"),
            (r"(?=[\"'$])", Text, ("#pop", "arguments")),
            (r"(?:\{[^\s{}]*\}|[^\s|<>()\[\]{};\"'$&#])+", Name.Function, ("#pop", "arguments")),
            (r"", Text, ("#pop", "arguments")),
        ],
        "arguments": [
            # The pipeline goes on in the next line.
            (r"\n(?=[ \t]*\|[ \t]*[a-z(./\"'$](?![^\n]*->))", Whitespace),
            (r"\n", Whitespace, "#pop"),
            (r"(?=[)\]};])", Text, "#pop"),
            (r"[ \t\r]+", Whitespace),
            (r"(?<![^ \t])(?://|#)[^\n]*", Comment.Single),
            (r"2>&1|&>>|&>|2>>|2>(?!&)|>>|>|<", Operator),
            (r"\|", Operator, "stage"),
            (r'\$"', String.Interpol, "fstring"),
            (r'"', String.Double, "dqstring"),
            (r"'[^'\n]*'", String.Single),
            (r"\.\.\.(?=[(a-zA-Z_])", Operator, "splat"),
            (r"\(", Punctuation, "paren"),
            (r"(?<![^ \t])--?[A-Za-z0-9][\w-]*", Name.Attribute),
            # A bare word, with its braces and brackets. No word of the language is a keyword here.
            (r"(?:\{[^\s{}]*\}|\[[^\s\[\]]*\]|[^\s|<>()\[\]{};\"'$&])+", String.Other),
            (r".", Text),
        ],
        "splat": [
            (r"\(", Punctuation, ("#pop", "paren")),
            (r"[a-zA-Z_]\w*", Name.Variable, "#pop"),
            (r"", Text, "#pop"),
        ],
        "stage": [
            (r"[ \t]+", Whitespace),
            (r"\(", Punctuation, ("#pop", "paren")),
            (r"(?:\{[^\s{}]*\}|[^\s|<>()\[\]{};\"'$&#])+", Name.Function, "#pop"),
            (r"", Text, "#pop"),
        ],
        "environment": [
            (r"([A-Za-z_]\w*)([ \t]*)(=)", bygroups(Name.Variable, Whitespace, Operator)),
            (r"\}", Punctuation, "#pop"),
            include("root"),
        ],

        # Code inside of brackets, until the one that closes them.
        "paren": [
            (r"\)", Punctuation, "#pop"),
            (r"\(", Punctuation, "#push"),
            include("root"),
        ],
        "braces": [
            (r"\}", Punctuation, "#pop"),
            (r"\{", Punctuation, "#push"),
            include("root"),
        ],
        "hole": [
            (r"\}", String.Interpol, "#pop"),
            (r"\{", Punctuation, "braces"),
            include("root"),
        ],

        # $"text {expression} text"
        "fstring": [
            (r'[^"\\{}]+', String.Interpol),
            (r"\{\{|\}\}", String.Escape),
            (r'\\(?:["\\ntr$`{}]|u\{[0-9a-fA-F]{1,6}\})', String.Escape),
            (r"\{", String.Interpol, "hole"),
            (r'"', String.Interpol, "#pop"),
            (r"[\\}]", String.Interpol),
        ],

        # "text": nothing in it is replaced.
        "dqstring": [
            (r'[^"\\]+', String.Double),
            (r'\\(?:["\\ntr$`]|u\{[0-9a-fA-F]{1,6}\})', String.Escape),
            (r'"', String.Double, "#pop"),
            (r"\\", String.Double),
        ],
    }


class EndoPromptLexer(TextLexer):
    """What is typed at the prompt (``endo-prompt`` blocks), shown as plain text."""

    name = "Endo prompt"
    aliases = ["endo-prompt"]
    filenames = []
