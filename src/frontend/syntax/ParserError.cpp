// SPDX-License-Identifier: Apache-2.0
// The messages of the parser, and how it goes on after an error.
#include <algorithm>
#include <array>
#include <format>
#include <utility>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Table.hpp>
#include <libunicode/utf8.h>

namespace endo::frontend::syntax
{

namespace
{
    /// A token or word that has a meaning at the prompt or in other languages, but not here. `{}` in the
    /// message and the hint stands for its text.
    struct ForeignToken
    {
        Token kind;               ///< The token.
        Word word;                ///< The word, if the token is one.
        std::string_view message; ///< What is wrong.
        std::string_view hint;    ///< What to write instead.
    };

    constexpr auto ForeignTokens = std::array {
        ForeignToken { .kind = Token::Identifier,
                       .word = Word::Return,
                       .message = "'return' is not available in files",
                       .hint = "the last expression of a function is its result" },
        ForeignToken { .kind = Token::DollarName,
                       .word = Word::None,
                       .message = "'${}' is not available in files",
                       .hint = "write {} for a value of this file, or env \"{}\" for the environment" },
        ForeignToken { .kind = Token::DollarBraceName,
                       .word = Word::None,
                       .message = "'${{}}' is not available in files",
                       .hint = "write {} for a value of this file, or env \"{}\" for the environment" },
        ForeignToken { .kind = Token::DollarBraceParam,
                       .word = Word::None,
                       .message = "'${…}' is only available at the prompt",
                       .hint = "read a variable of the environment with env \"NAME\"" },
        ForeignToken { .kind = Token::DollarNumber,
                       .word = Word::None,
                       .message = "'${}' is not available in files",
                       .hint = "the arguments of a script are in the list 'args'" },
        ForeignToken { .kind = Token::DollarQuestion,
                       .word = Word::None,
                       .message = "'$?' is only available at the prompt",
                       .hint = "" },
        ForeignToken { .kind = Token::DollarNot,
                       .word = Word::None,
                       .message = "'$!' is only available at the prompt",
                       .hint = "" },
        ForeignToken { .kind = Token::DollarDollar,
                       .word = Word::None,
                       .message = "'$$' is only available at the prompt",
                       .hint = "" },
        ForeignToken { .kind = Token::DollarRndOpen,
                       .word = Word::None,
                       .message = "'$(…)' is not available in files",
                       .hint = "write (& command)?" },
        ForeignToken { .kind = Token::Backtick,
                       .word = Word::None,
                       .message = "backticks are not available in files",
                       .hint = "write (& command)?" },
        ForeignToken { .kind = Token::DollarDblRndOpen,
                       .word = Word::None,
                       .message = "'$((…))' is not available in files",
                       .hint = "write the calculation without '$' and the outer parentheses" },
    };

    /// What was probably meant by a token that does not belong where it stands.
    struct ConfusionHint
    {
        Token kind;            ///< The token.
        Word word;             ///< The word, if the token is one.
        std::string_view hint; ///< The advice.
    };

    constexpr auto StatementHint =
        std::string_view { "this is a statement, not a value; write it on a line of its own" };

    constexpr auto ConfusionHints = std::array {
        ConfusionHint { .kind = Token::Equal,
                        .word = Word::None,
                        .hint = "'let x = …' defines a name, 'x <- …' changes it, and 'x == …' compares" },
        ConfusionHint { .kind = Token::Caret, .word = Word::None, .hint = "the power operator is '**'" },
        ConfusionHint {
            .kind = Token::Comma, .word = Word::None, .hint = "a tuple needs parentheses, as in (a, b)" },
        ConfusionHint { .kind = Token::Identifier, .word = Word::For, .hint = StatementHint },
        ConfusionHint { .kind = Token::Identifier, .word = Word::While, .hint = StatementHint },
        ConfusionHint { .kind = Token::Identifier, .word = Word::Break, .hint = StatementHint },
        ConfusionHint { .kind = Token::Identifier, .word = Word::Continue, .hint = StatementHint },
        ConfusionHint { .kind = Token::Identifier, .word = Word::Yield, .hint = StatementHint },
    };

    /// @return The row of a table for a token, or null.
    template <typename Table>
    [[nodiscard]] auto const* rowOf(Table const& table, SyntaxToken const& token) noexcept
    {
        return findRowIf(table,
                         [&](auto const& row) { return row.kind == token.kind && row.word == token.word; });
    }

    /// @return A text with each `{}` replaced.
    [[nodiscard]] std::string filled(std::string_view pattern, std::string_view text)
    {
        constexpr auto Hole = std::string_view { "{}" };
        auto result = std::string {};
        auto hole = pattern.find(Hole);
        while (hole != std::string_view::npos)
        {
            result += pattern.substr(0, hole);
            result += text;
            pattern.remove_prefix(hole + Hole.size());
            hole = pattern.find(Hole);
        }
        result += pattern;
        return result;
    }
} // namespace

/// Reports an error, and lets the parser go on. There is only one error for each place.
void Parser::report(SourceRange range, std::string message, std::string hint)
{
    if (_lastError && _lastError->line == range.line && _lastError->column == range.column)
        return;
    _lastError = range;
    _diagnostics.error(range, std::move(message), std::move(hint));
}

/// Reports an error, and gives up the current statement.
void Parser::fail(SourceRange range, std::string message, std::string hint)
{
    if (_failed)
        return;
    // What is missing at the end of the file is probably in the comment.
    if (_cursor.unclosedComment())
        reportUnclosedComment();
    else
        report(range, std::move(message), std::move(hint));
    _end.range = _cursor.current().range;
    _failed = true;
}

/// Fails because of the current token.
/// @param expected What should be there instead.
/// @param hint What to do; if empty, what was probably meant by the token.
void Parser::failExpected(std::string_view expected, std::string_view hint)
{
    if (_failed)
        return;
    auto const& token = peek();
    auto const isLineEnd = isBoundary(token);
    if (isLineEnd || at(Token::EndOfInput))
    {
        auto const& last = _cursor.previousRange();
        fail({ .line = last.endLine,
               .column = last.endColumn,
               .endLine = last.endLine,
               .endColumn = last.endColumn + 1 },
             std::format(
                 "expected {}, but found {}", expected, isLineEnd ? "the end of the line" : describe(token)),
             std::string { hint });
        return;
    }
    if (failInvalidToken())
        return;
    if (auto const* const confusion = rowOf(ConfusionHints, token); hint.empty() && confusion != nullptr)
        hint = confusion->hint;
    fail(token.range,
         std::format("expected {}, but found {}", expected, describe(token)),
         std::string { hint });
}

/// Fails because a part of a construct is missing.
/// @param what The part, such as `'then'`.
/// @param relation How the part belongs to the construct, such as `after the condition of`.
/// @param opening The construct.
/// @param hint What to do.
void Parser::failExpected(std::string_view what,
                          std::string_view relation,
                          Opening const& opening,
                          std::string_view hint)
{
    if (_failed)
        return;
    failExpected(std::format("{} {} the '{}' at {}:{}",
                             what,
                             relation,
                             opening.text,
                             opening.range.line,
                             opening.range.column),
                 hint);
}

/// Fails because no expression starts at the current token.
void Parser::failMissingExpr()
{
    // What stands on the line above belongs to another statement, unless it lacks this expression.
    auto const isAtLineStart = peek().isFirstOnLine && !isBoundary(peek());
    if (isAtLineStart || _cursor.previousText().empty())
        failExpected("an expression");
    else
        failExpected(std::format("an expression after '{}'", _cursor.previousText()));
}

/// Fails because nothing that is indented follows; see parseBody().
void Parser::failMissingBody(std::string_view opener, Opening const& opening)
{
    if (_failed)
        return;
    auto const& last = _cursor.previousRange();
    fail({ .line = last.endLine,
           .column = last.endColumn,
           .endLine = last.endLine,
           .endColumn = last.endColumn + 1 },
         std::format("expected a body after the '{}' of the '{}' at {}:{}, but found {}",
                     opener,
                     opening.text,
                     opening.range.line,
                     opening.range.column,
                     at(Token::EndOfInput) ? "the end of the file" : "a line that is not indented"),
         "write it on the same line, or on the lines below and further right");
}

void Parser::failNotSupported(std::string_view what)
{
    if (!_failed)
        fail(peek().range, std::format("{} are not supported yet", what));
}

void Parser::failTooDeep(SourceRange range)
{
    fail(range,
         "nested too deeply, split this expression",
         std::format("give parts of it a name with 'let'; {} levels are possible", MaxDepth));
}

void Parser::failUnclosedString(SourceRange const& start, std::string_view hint)
{
    if (_failed)
        return;
    _unclosedLine = start.line;
    fail(start, "the string that starts here is not closed", std::string { hint });
}

/// Fails if the current token can stand nowhere in a file, or if it is something that files write
/// differently.
/// @return Whether it did.
bool Parser::failInvalidToken()
{
    auto const& token = peek();
    if (auto const* const foreign = rowOf(ForeignTokens, token))
    {
        fail(token.range, filled(foreign->message, token.text), filled(foreign->hint, token.text));
        return true;
    }
    if (token.kind != Token::Invalid)
        return false;

    auto const first = _cursor.characterAt(token.range);
    if (first == U'\'')
    {
        failUnclosedString({ .line = token.range.line,
                             .column = token.range.column,
                             .endLine = token.range.line,
                             .endColumn = token.range.column + 1 });
        return true;
    }

    // What is left are characters without a meaning, alone or in the middle of a name.
    auto rest = std::string_view { token.text };
    auto wrong = first;
    while (!rest.empty())
    {
        auto const [character, length] = firstCharacterOf(rest);
        if (!isNameCharacter(character))
        {
            wrong = character;
            break;
        }
        rest.remove_prefix(length);
    }
    auto const written = unicode::to_utf8(wrong);
    if (wrong == U'=' || wrong == U'@')
        fail(token.range,
             std::format("{} is read as one word", describe(token)),
             std::format("put spaces around the '{}'", written));
    else if (wrong == ReplacementCharacter)
        fail(token.range, "this is not valid UTF-8", "save the file as UTF-8");
    else if (wrong > U' ' && wrong < 0x7F)
        fail(token.range, std::format("the character '{}' has no meaning here", written));
    else
        fail(token.range,
             std::format("the character U+{:04X} has no meaning here", static_cast<uint32_t>(wrong)),
             "it may be invisible; delete it and write the line again");
    return true;
}

/// Takes a word that has to come next in a construct.
/// @param word The word.
/// @param text How it is written.
/// @param relation How it belongs to the construct, such as `after the condition of`.
/// @param opening The construct.
/// @param hint What to do if it is missing.
void Parser::expectWord(Word word,
                        std::string_view text,
                        std::string_view relation,
                        Opening const& opening,
                        std::string_view hint)
{
    if (atWord(word))
        take();
    else
        failExpected(std::format("'{}'", text), relation, opening, hint);
}

/// Takes a token that has to come next in a construct; see expectWord().
void Parser::expect(Token kind, std::string_view relation, Opening const& opening, std::string_view hint)
{
    if (at(kind) && continuesConstruct(peek()))
        take();
    else
        failExpected(describe({ .kind = kind }), relation, opening, hint);
}

/// Reports a tab in the indentation of the current token, unless there was one before.
void Parser::reportTab()
{
    auto const& token = peek();
    if (_hasReportedTab || !token.hasTabInIndent)
        return;
    _hasReportedTab = true;
    report({ .line = token.range.line,
             .column = 1,
             .endLine = token.range.line,
             .endColumn = token.range.column },
           "use spaces for indentation, not tabs");
}

void Parser::reportUnclosedComment()
{
    if (auto const comment = _cursor.unclosedComment())
        report(*comment, "the comment that starts here is not closed", "add '*)' at its end");
}

/// Goes on after an error, at the next line that starts a statement in the first column. It continues
/// with a fresh lexer, since the error may have left the old one inside of a string.
/// @param statement The first token of the statement with the error.
void Parser::recover(std::size_t statement)
{
    auto const& token = _cursor.current();
    auto const isNextStatement = token.isFirstOnLine && token.range.column == 1 && token.serial != statement;
    auto line = _unclosedLine.value_or(isNextStatement ? token.range.line - 1 : token.range.line);
    _failed = false;
    _unclosedLine.reset();
    _placeholders = {};
    do
    {
        _cursor.restartBelow(line);
        line = _cursor.current().range.line;
    } while (!at(Token::EndOfInput) && !peek().startsStatement());
    reportTab();
}

} // namespace endo::frontend::syntax
