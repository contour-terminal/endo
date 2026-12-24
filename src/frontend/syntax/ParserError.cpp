// SPDX-License-Identifier: Apache-2.0
// The messages of the parser, and how it goes on after an error.
#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <utility>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/DroppedSyntax.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/ShellText.hpp>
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
        bool comesToThePrompt {}; ///< Whether the prompt has it, so that it is only missing in files.
    };

    constexpr auto ForeignTokens = std::array {
        ForeignToken { .kind = Token::Identifier,
                       .word = Word::Return,
                       .message = "'return' is not available in files",
                       .hint = "the last expression of a function is its result" },
        ForeignToken { .kind = Token::Identifier,
                       .word = Word::As,
                       .message = "reading data with 'as' and a type is not available",
                       .hint =
                           "use Json.query; 'as' only stands in patterns, where it names the whole value" },
        ForeignToken { .kind = Token::DollarName,
                       .word = Word::None,
                       .message = "'${}' is not available in files",
                       .hint = "",
                       .comesToThePrompt = true },
        ForeignToken { .kind = Token::DollarBraceName,
                       .word = Word::None,
                       .message = "'${{}}' is not available in files",
                       .hint = "",
                       .comesToThePrompt = true },
        ForeignToken { .kind = Token::DollarBraceParam,
                       .word = Word::None,
                       .message = "'${…}' with an operator is not available",
                       .hint = R"(write an expression with env "{}", such as (env "{}" ?| "…"))" },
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
                       .message = "'$!' is not available",
                       .hint = "'jobs' shows the jobs" },
        ForeignToken { .kind = Token::DollarDollar,
                       .word = Word::None,
                       .message = "'$$' is not available",
                       .hint = "'jobs' shows the jobs" },
        ForeignToken { .kind = Token::DollarRndOpen,
                       .word = Word::None,
                       .message = "'$(…)' is not available in files",
                       .hint = "write (& command)?",
                       .comesToThePrompt = true },
        ForeignToken { .kind = Token::Backtick,
                       .word = Word::None,
                       .message = "backticks are not available in files",
                       .hint = "write (& command)?" },
        ForeignToken { .kind = Token::DollarDblRndOpen,
                       .word = Word::None,
                       .message = "'$((…))' is not available in files",
                       .hint = "write the calculation without '$' and the outer parentheses, as in (1 + 2)" },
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

    /// @return The place right behind another one, where something is missing.
    [[nodiscard]] SourceRange behind(SourceRange const& range) noexcept
    {
        return { .line = range.endLine,
                 .column = range.endColumn,
                 .endLine = range.endLine,
                 .endColumn = range.endColumn + 1 };
    }

    /// What is wrong with characters that do not look like what they are. `{}` in the message stands for
    /// the character, or for its number.
    struct LookInfo
    {
        CharacterLook look;       ///< What they do.
        std::string_view message; ///< What is wrong.
        std::string_view hint;    ///< What to do.
    };

    constexpr auto LookInfos = std::array {
        LookInfo { .look = CharacterLook::CurlyQuote,
                   .message = "the character '{}' has no meaning here",
                   .hint = "use straight quotes" },
        LookInfo {
            .look = CharacterLook::Invisible, .message = "invisible character {}", .hint = "delete it" },
        LookInfo { .look = CharacterLook::DirectionChange,
                   .message = "invisible character {}",
                   .hint = "delete it; it changes the direction of the text, so that code can look different "
                           "from what it does" },
    };

    /// @return How a character without a shape of its own is named.
    [[nodiscard]] std::string numberOf(char32_t character)
    {
        return std::format("U+{:04X}", static_cast<uint32_t>(character));
    }

    /// @return The message about a character that does not look like what it is.
    [[nodiscard]] std::string messageFor(LookInfo const& info, char32_t character)
    {
        auto const isVisible = info.look == CharacterLook::CurlyQuote;
        return filled(info.message, isVisible ? unicode::to_utf8(character) : numberOf(character));
    }
} // namespace

/// Reports an error, and lets the parser go on. There is only one error for each place.
void Parser::report(SourceRange range, std::string message, std::string hint)
{
    auto const isAtSamePlace = [&](std::optional<SourceRange> const& other) {
        return other && other->line == range.line && other->column == range.column;
    };
    if (_isQuiet || isAtSamePlace(_lastError) || isAtSamePlace(_lastDirectionChange))
        return;
    _lastError = range;
    _diagnostics.error(range, std::move(message), std::move(hint));
}

/// Reports an error, and gives up the current statement.
void Parser::fail(SourceRange range, std::string message, std::string hint)
{
    if (_failed)
        return;
    // Errors in complete text can also be found at its end, but their place is in front of it.
    auto const& last = _cursor.previousRange();
    auto const isBehindText =
        _cursor.current().kind == Token::EndOfInput
        && std::pair { range.line, range.column } >= std::pair { last.endLine, last.endColumn };
    _isIncomplete = _isIncomplete || isBehindText || _unclosedLine || _cursor.unclosedComment();
    // What is missing at the end of the file is probably in the comment.
    if (_cursor.unclosedComment())
        reportUnclosedComment();
    else
        report(range, std::move(message), std::move(hint));
    _end.range = _cursor.current().range;
    _hasFailedInBrackets = _layout.surrounding != Surrounding::Statement;
    _failed = true;
}

/// Fails because something is missing that has to stand on the same line, so that no further line helps.
/// @param expected What it is.
void Parser::failIncurably(std::string_view expected)
{
    if (_failed)
        return;
    failExpected(expected);
    _isIncomplete = false;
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
        fail(behind(_cursor.previousRange()),
             std::format(
                 "expected {}, but found {}", expected, isLineEnd ? "the end of the line" : describe(token)),
             std::string { hint });
        return;
    }
    if (failInvalidToken())
        return;
    if (auto const* const confusion = rowOf(ConfusionHints, token); hint.empty() && confusion != nullptr)
        hint = confusion->hint;
    auto address = addressHint();
    fail(token.range,
         std::format("expected {}, but found {}", expected, describe(token)),
         address.empty() ? std::string { hint } : std::move(address));
}

/// @return A part of a construct and the place of the construct, for a message.
std::string Parser::partOf(std::string_view what, std::string_view relation, Opening const& opening)
{
    return std::format(
        "{} {} the '{}' at {}:{}", what, relation, opening.text, opening.range.line, opening.range.column);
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
    // A clause on the next line may stand right, and only this part is missing.
    auto const isRight = canClauseFollow() && peek().isFirstOnLine;
    if (!isRight && failMisplacedClause())
        return;
    failExpected(partOf(what, relation, opening), hint);
}

/// Fails because the word behind a condition is missing. If the next line has been read as a part of the
/// condition, the word belongs in front of that line.
void Parser::failMissingCloser(HeadRule const& rule, Opening const& opening)
{
    if (_failed)
        return;
    if (startsClause(peek()))
    {
        auto const isLoop = rule.closer == Word::Do && findClauseRule(peek(), ClauseOwner::Loop) != nullptr;
        failClause(isLoop ? ClausePlace::AtLoop : ClausePlace::Elsewhere);
        return;
    }
    if (at(Token::Semicolon))
    {
        fail(peek().range,
             forDialect(std::format("a ';' before {} is not available in files", rule.text)),
             std::format("write {} without it", rule.text));
        return;
    }
    auto const hint = at(Token::Equal) ? std::string_view { "'==' compares two values" } : rule.hint;
    auto const isLineEnd = _headLine || (peek().isFirstOnLine && !at(Token::EndOfInput));
    if (isLineEnd)
        fail(behind(_headLine.value_or(_cursor.previousRange())),
             std::format("expected {}, but found the end of the line",
                         partOf(rule.text, rule.relation, opening)),
             std::string { hint });
    else
        failExpected(partOf(rule.text, rule.relation, opening), hint);
}

/// Fails because no expression starts at the current token.
void Parser::failMissingExpr()
{
    if (!canClauseFollow() && failMisplacedClause())
        return;
    failReservedAs();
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
    fail(behind(_cursor.previousRange()),
         std::format("expected a body after the '{}' of the '{}' at {}:{}, but found {}",
                     opener,
                     opening.text,
                     opening.range.line,
                     opening.range.column,
                     at(Token::EndOfInput) ? "the end of the file" : "a line that is not indented"),
         "write it on the same line, or on the lines below and further right");
}

/// Fails because a line with an operator applies to a whole construct, whose next part stands behind it.
/// @param construct The first word of the construct. The current token starts its next branch or arm.
/// @param operatorRange The operator.
void Parser::failSplit(std::string_view construct, SourceRange const& operatorRange)
{
    auto const& token = peek();
    fail(operatorRange,
         std::format("this line belongs to the whole '{}', but the {} at {}:{} still belongs to it",
                     construct,
                     describe(token),
                     token.range.line,
                     token.range.column),
         std::string { continueBodyHint() });
}

/// @return How a line that begins with an operator is made to belong to the body above it.
std::string_view Parser::continueBodyHint() const noexcept
{
    return "to continue the body, put the body on lines of its own, and start this line in the same column";
}

/// Fails if the current token is an operator that would apply to a loop, which has no value.
/// @param opening The loop.
void Parser::failOperatorBehindLoop(Opening const& opening)
{
    auto const& token = peek();
    auto const isForLoop =
        _layout.surrounding != Surrounding::Statement || token.layoutColumn > _layout.column;
    if (isOperatorOnNewLine(token) && !isBoundary(token) && isForLoop && !dividesLine())
        fail(token.range,
             std::format(
                 "this line belongs to the whole '{}', but a '{}' has no value", opening.text, opening.text),
             std::string { continueBodyHint() });
}

/// Fails if the current token starts a line in brackets that is no further right than the one above with an
/// operator, but would continue it.
/// @param operatorToken The operator.
void Parser::failBesideOperator(SyntaxToken const& operatorToken)
{
    auto const& token = peek();
    if (!token.isFirstOnLine || token.layoutColumn > operatorToken.layoutColumn || isBoundary(token)
        || isOperatorOnNewLine(token) || (findOperator(token) == nullptr && !startsArgument()))
        return;
    fail(token.range,
         std::format("this line is not further right than the one that starts with {} at {}:{}",
                     describe(operatorToken),
                     operatorToken.range.line,
                     operatorToken.range.column),
         "to continue that line, indent this one further");
}

/// Fails because the current token is a string, or its start, where a tick starts the name of a type.
void Parser::failSingleQuotes()
{
    fail(peek().range,
         "a string in a type or clause cannot have single quotes",
         std::format("write \"{}\"", peek().text));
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

/// Fails if the current token is `as`, where a name or value has to stand, so it is not about reading data.
void Parser::failReservedAs()
{
    if (peek().word == Word::As && !isBoundary(peek()))
        fail(peek().range, "'as' is a reserved word", "choose another name");
}

/// Fails because the current token stands where a name is defined, but is a word of the language.
void Parser::failWordAsName()
{
    failExpected("a name",
                 std::format("{} is a word of the language; choose another name", describe(peek())));
}

/// @return Whether a token stands for a value at the prompt but not in a file, such as `$1`.
bool Parser::isForeignValue(SyntaxToken const& token) noexcept
{
    return token.kind != Token::Identifier && rowOf(ForeignTokens, token) != nullptr;
}

/// Fails if the current token starts with the `'` of a name such as `x'`, which F# has. The `'` in `don't` is
/// something else.
/// @return Whether it did.
bool Parser::failPrime()
{
    // The words of commands are no names.
    if (_cursor.mode() == ReadMode::Command)
        return false;
    auto const& token = peek();
    auto const front = _cursor.previousRange();
    auto const isTouching = front.endLine == token.range.line && front.endColumn == token.range.column;
    if (!isTouching || front.line != front.endLine || _cursor.characterAt(token.range) != U'\'')
        return false;
    auto const name = simpleName(_cursor.restOfLine(front));
    auto const behind = _cursor.restOfLine(token.range).substr(1);
    if (name.empty() || (!behind.empty() && isNameByte(behind.front())))
        return false;
    fail({ .line = token.range.line,
           .column = token.range.column,
           .endLine = token.range.line,
           .endColumn = token.range.column + 1 },
         "names cannot have a '",
         std::format("write {}2, or another name", shownCode(name)));
    return true;
}

/// Fails if the current token can stand nowhere in a file, or if it is something that files write
/// differently.
/// @param hint What to write instead, if more is known about it than its kind.
/// @return Whether it did.
bool Parser::failInvalidToken(std::optional<std::string> const& hint)
{
    auto const& token = peek();
    if (!hint && failPrime())
        return true;
    // The prompt has these, so they only stand in the wrong place.
    if (_dialect == Dialect::Prompt && std::ranges::contains(ExpansionStarts, token.kind))
        return false;
    if (auto const* const foreign = rowOf(ForeignTokens, token))
    {
        auto subject = token.text;
        if (at(Token::DollarBraceParam))
        {
            auto inside = _cursor.restOfLine(token.range);
            inside.remove_prefix(std::min(inside.find_first_not_of("${#!"), inside.size()));
            auto const name = simpleName(inside);
            subject = std::string { name.empty() ? std::string_view { "name" } : shownCode(name) };
        }
        auto advice = hint.value_or(filled(foreign->hint, subject));
        if (!hint && at(Token::Backtick) && _dialect == Dialect::Prompt)
        {
            advice = backtickHint(_cursor.restOfLine(token.range));
        }
        else if (!hint && (at(Token::DollarRndOpen) || at(Token::Backtick)))
        {
            advice = readSubstitution(_cursor.restOfLine(token.range), SubstitutionPlace::Code).expression;
            advice.insert(0, advice.empty() ? "" : "write ");
        }
        else if (!hint && (at(Token::DollarName) || at(Token::DollarBraceName)))
        {
            auto const name = shownCode(token.text);
            advice = originHint(canBeInFile(name) ? name : "", std::format("env \"{}\"", name));
        }
        auto message = filled(foreign->message, token.text);
        if (!foreign->comesToThePrompt)
            message = forDialect(std::move(message));
        fail(token.range, std::move(message), std::move(advice));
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
                             .endColumn = token.range.column + 1 },
                           hint ? std::string_view { *hint } : UnclosedStringHint);
        return true;
    }

    if (first == U'$')
    {
        fail(token.range,
             "this '$' has no meaning in files",
             hint.value_or(
                 "write '$' in single quotes for the character; the arguments of a script are in the "
                 "list 'args'"));
        return true;
    }

    // What is left are characters without a meaning, alone or in the middle of a name.
    auto rest = std::string_view { token.text };
    auto wrong = first;
    auto column = token.range.column;
    while (!rest.empty())
    {
        auto const [character, length] = firstCharacterOf(rest);
        if (!isNameCharacter(character))
        {
            wrong = character;
            break;
        }
        rest.remove_prefix(length);
        ++column;
    }
    if (auto const* const info = findRow(LookInfos, lookOf(wrong), &LookInfo::look))
    {
        column = rest.empty() ? token.range.column : column;
        fail({ .line = token.range.line,
               .column = column,
               .endLine = token.range.line,
               .endColumn = column + 1 },
             messageFor(*info, wrong),
             std::string { info->hint });
        return true;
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
             std::format("the character {} has no meaning here", numberOf(wrong)),
             "it may be invisible; delete it and write the line again");
    return true;
}

/// @return A message about syntax that no shell of Endo has: at the prompt, it does not speak of files.
std::string Parser::forDialect(std::string message) const
{
    /// What a message about files says, and what it says in a typed line.
    struct Wording
    {
        std::string_view inFile;
        std::string_view atPrompt;
    };

    constexpr auto Wordings = std::to_array<Wording>({
        { .inFile = "commands in files", .atPrompt = "commands here" },
        { .inFile = " in files", .atPrompt = "" },
        // A command that is not in a body or in parentheses can have it.
        { .inFile = "is only available at the prompt", .atPrompt = "is not possible here" },
    });
    auto const* const wording =
        findRowIf(Wordings, [&](Wording const& row) { return message.contains(row.inFile); });
    if (_dialect == Dialect::Prompt && wording != nullptr)
        message.replace(message.find(wording->inFile), wording->inFile.size(), wording->atPrompt);
    return message;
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

/// Reports what is wrong with the look of the source up to the current token: a tab in its indentation,
/// unless there was one before, and characters that change the direction of the text.
void Parser::inspectToken()
{
    // This is no matter of the grammar, so another mistake does not explain it.
    auto const isQuiet = std::exchange(_isQuiet, false);
    while (auto const place = _cursor.nextDirectionChange())
    {
        auto const character = _cursor.characterAt(*place);
        if (auto const* const info = findRow(LookInfos, lookOf(character), &LookInfo::look))
            report(*place, messageFor(*info, character), std::string { info->hint });
        _lastDirectionChange = place;
    }

    _isQuiet = isQuiet;

    auto const& token = peek();
    if (_dialect == Dialect::Prompt || _isQuiet || _hasReportedTab || !token.hasTabInIndent)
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
    auto const comment = _cursor.unclosedComment();
    if (!comment)
        return;
    // It takes the rest of the file, so nothing else will tell.
    auto const isQuiet = std::exchange(_isQuiet, false);
    report(*comment, "the comment that starts here is not closed", "add '*)' at its end");
    _isQuiet = isQuiet;
}

/// @return Whether a clause may stand behind the current expression or the brackets around it, so that
///         something else is wrong if the clause comes too early.
bool Parser::canClauseFollow() const noexcept
{
    constexpr auto Terminators =
        std::array { Terminator::Enclosed, Terminator::Clause, Terminator::Condition };
    return std::ranges::contains(Terminators, _layout.terminator);
}

/// @param statement The first token of the statement with the error.
/// @param columns The columns in which a statement can start where the parser goes on.
/// @return The line behind which a line to go on is looked for.
uint32_t Parser::lineToSkipFrom(uint32_t statement, std::span<uint32_t const> columns) const noexcept
{
    auto const& token = _cursor.current();
    auto const isNextStatement = _cursor.isAtLineStart() && token.serial != statement
                                 && std::ranges::contains(columns, token.layoutColumn);
    return _unclosedLine.value_or(isNextStatement ? token.range.line - 1 : token.range.line);
}

/// Goes on after an error, at the next line that starts a statement of the file, or of a module around the
/// current place. It continues with a fresh lexer, since the error may have left the old one inside of a
/// string.
/// @param statement The first token of the statement with the error.
/// @return The names that the skipped text seems to define.
std::vector<std::string> Parser::recover(uint32_t statement)
{
    auto const skipped = _cursor.current().range;
    auto line = lineToSkipFrom(statement, _memberColumns);
    _failed = false;
    _isQuiet = false;
    _searchedLine = 0;
    _unclosedLine.reset();
    _placeholders = {};
    do
    {
        _cursor.restartBelow(line, _memberColumns, line);
        line = _cursor.current().range.line;
    } while (!at(Token::EndOfInput)
             && (!peek().startsStatement() || !std::ranges::contains(_memberColumns, peek().layoutColumn)));
    auto const end = _cursor.current().range.line + (_cursor.current().kind == Token::EndOfInput ? 1 : 0);
    auto names = namesDefinedIn(_cursor.textUpTo(skipped, end));
    readFirst();
    return names;
}

/// @param line A line that starts in the column of the current block.
/// @return Whether it looks like a statement, so that the parser can go on there.
bool Parser::canGoOnAt(uint32_t line) const noexcept
{
    // The words that no element of a list or argument starts with, which can stand on lines of their own too.
    constexpr auto StatementWords = std::array { Word::Let, Word::While, Word::For };
    constexpr auto OtherStarts = std::string_view { "([{\"$&'" };
    auto const text = _cursor.textBehindIndentation(line);
    auto const name = text.substr(0, text.find_first_of(" \t"));
    auto const* const info = findWord(name);
    if (_hasFailedInBrackets)
        return info != nullptr && std::ranges::contains(StatementWords, info->word);
    if (info != nullptr)
        return info->role != WordRole::Continuation;
    return !text.empty()
           && (isLetter(text.front()) || isDigit(text.front()) || OtherStarts.contains(text.front()));
}

/// Goes on after an error at the next line of the current block, unless the block ends before one that looks
/// like a statement. Then the blocks around it can do the same, so each level of a function loses only its
/// own statement.
/// @param statement The first token of the statement with the error.
/// @return The names that the skipped text seems to define; nothing if the parser does not go on.
std::optional<std::vector<std::string>> Parser::recoverInBlock(uint32_t statement)
{
    if (!_failed || _layout.surrounding != Surrounding::Statement)
        return std::nullopt;
    auto const column = _layout.column;
    auto const firstSkipped = lineToSkipFrom(statement, std::span { &column, 1 });
    // An inner block has seen the lines in front of this one, and they are all further right.
    auto line = std::max(firstSkipped, _searchedLine);
    do
        line = _cursor.nextLineInBlock(line, column);
    while (_cursor.columnOfLine(line) == column && !_cursor.textBehindIndentation(line).empty()
           && !canGoOnAt(line));
    if (_cursor.textBehindIndentation(line).empty() || _cursor.columnOfLine(line) < column)
    {
        _searchedLine = line - 1;
        return std::nullopt;
    }

    auto const skipped = _cursor.current().range;
    _cursor.restartBelow(line - 1, std::span { &column, 1 }, firstSkipped);
    auto names = namesDefinedIn(_cursor.textUpTo(skipped, line));
    _failed = false;
    _isQuiet = true;
    _searchedLine = 0;
    _unclosedLine.reset();
    readFirst();
    return names;
}

/// Calls recover() in a list of statements, and adds an ErrorStmt with the names that were skipped. Without
/// any it is added too: it tells the later steps that the statement in front of it may be read in a wrong
/// way.
void Parser::recoverIn(std::vector<StmtPtr>& statements, uint32_t statement)
{
    auto const range = _cursor.current().range;
    auto names = recover(statement);
    auto const isTold =
        !statements.empty() && std::holds_alternative<ErrorStmt>(statements.back()->node) && names.empty();
    if (!isTold)
        statements.push_back(make<Stmt>(range, ErrorStmt { .names = std::move(names) }));
}

} // namespace endo::frontend::syntax
