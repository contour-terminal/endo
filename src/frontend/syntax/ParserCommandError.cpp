// SPDX-License-Identifier: Apache-2.0
// What the parser says about parts of commands that only a shell understands.

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/DroppedSyntax.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TextFunctions.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// A token that has a meaning in other shells or in an expression, but none in a command. `{}` in the
    /// message stands for the token.
    struct ForeignOperator
    {
        Token kind;               ///< The token.
        std::string_view message; ///< What is wrong.
        std::string_view hint;    ///< What to write instead.
    };

    constexpr auto NoMeaning = std::string_view { "{} has no meaning in a command" };
    constexpr auto QuoteHint =
        std::string_view { "if it belongs to an argument, put the argument in quotes" };
    constexpr auto SeparatorHint =
        std::string_view { "write each command on a line of its own, or put it in parentheses" };

    constexpr auto ForeignOperators = std::array {
        ForeignOperator { .kind = Token::AmpAmp,
                          .message = "'&&' between commands is only available at the prompt",
                          .hint = "write each command on a line of its own; one that fails ends the rest" },
        ForeignOperator { .kind = Token::PipePipe,
                          .message = "'||' between commands is only available at the prompt",
                          .hint = "handle the error with 'try … with', or 'match (& cmd) with'" },
        ForeignOperator { .kind = Token::Ampersand,
                          .message = "running a command in the background is only available at the prompt",
                          .hint = QuoteHint },
        ForeignOperator { .kind = Token::LessLess, .message = NoHereDocument, .hint = InputHint },
        ForeignOperator { .kind = Token::LessLessDash, .message = NoHereDocument, .hint = InputHint },
        ForeignOperator { .kind = Token::LessLessLess,
                          .message = "'<<<' is only available at the prompt",
                          .hint = InputHint },
        ForeignOperator { .kind = Token::Semicolon,
                          .message = "';' does not separate commands in files",
                          .hint = SeparatorHint },
        ForeignOperator { .kind = Token::DblSemicolon,
                          .message = "';' does not separate commands in files",
                          .hint = SeparatorHint },
        ForeignOperator { .kind = Token::GreaterEqual, .message = NoMeaning, .hint = QuoteHint },
        ForeignOperator { .kind = Token::LessEqual, .message = NoMeaning, .hint = QuoteHint },
        ForeignOperator { .kind = Token::LeftArrow, .message = NoMeaning, .hint = QuoteHint },
        ForeignOperator { .kind = Token::NotEqual, .message = NoMeaning, .hint = QuoteHint },
    };

    /// The arguments of `find` that start a command, which a `;` ends.
    constexpr auto CommandOptions = std::array<std::string_view, 4> { "-exec", "-execdir", "-ok", "-okdir" };

    /// @return The text of an argument, if it is only one word or string.
    [[nodiscard]] std::string_view textOf(CommandArgument const& argument) noexcept
    {
        if (argument.parts.size() != 1)
            return {};
        auto const& part = argument.parts.front();
        auto const* const string = part.value ? std::get_if<StringLit>(&part.value->node) : nullptr;
        return string != nullptr ? std::string_view { string->value } : std::string_view { part.text };
    }

    /// @return Whether a command has an argument that starts another command, which a `;` has to end.
    [[nodiscard]] bool runsOther(CommandExpr const& command)
    {
        auto const* const program = std::get_if<ProgramStage>(&command.stages.back());
        if (program == nullptr)
            return false;
        auto isOpen = false;
        auto previous = std::string_view {};
        for (auto const& argument: program->arguments)
        {
            auto const text = textOf(argument);
            if (std::ranges::contains(CommandOptions, text))
                isOpen = true;
            else if (text == ";" || (text == "+" && previous == "{}"))
                isOpen = false;
            previous = text;
        }
        return isOpen;
    }

    /// A word of a command.
    struct WordPlace
    {
        CommandPart part = CommandPart::Argument; ///< What it is.
        SourceRange start;                        ///< Where it starts.
    };

    /// @param command The command so far.
    /// @param token The token behind it.
    /// @return The word that the token continues, or the argument that it starts.
    [[nodiscard]] WordPlace wordOf(CommandExpr const& command, SyntaxToken const& token) noexcept
    {
        auto const isNew = token.hasSpaceBefore || token.isFirstOnLine;
        auto const isContinued = [&](SourceRange const& range) {
            return !isNew && range.endLine == token.range.line && range.endColumn == token.range.column;
        };
        if (auto const* const function = std::get_if<FunctionStage>(&command.stages.back()))
            return { .part = CommandPart::Argument, .start = isNew ? token.range : function->range };
        auto const& program = std::get<ProgramStage>(command.stages.back());
        auto const& [arguments, redirects] = std::tie(program.arguments, program.redirects);
        if (!redirects.empty() && redirects.back().target && isContinued(redirects.back().target->range))
            return { .part = CommandPart::Target, .start = redirects.back().target->range };
        if (isContinued(program.program.range))
            return { .part = CommandPart::Program, .start = program.program.range };
        return { .part = CommandPart::Argument,
                 .start = !arguments.empty() && isContinued(arguments.back().range) ? arguments.back().range
                                                                                    : token.range };
    }

    /// @param rest What follows a `&` on its line.
    /// @param closer The `]` or `}` that ends the command, if any.
    /// @return Whether the command ends there.
    [[nodiscard]] bool endsCommand(std::string_view rest, char closer) noexcept
    {
        constexpr auto Ends = std::array<std::string_view, 4> { ")", "#", "//", "(*" };
        rest.remove_prefix(std::min(rest.find_first_not_of(" \t"), rest.size()));
        return rest.empty() || (closer != '\0' && rest.front() == closer)
               || std::ranges::any_of(Ends, [&](std::string_view end) { return rest.starts_with(end); });
    }

    /// Finds the end of a value that is written as in other shells: `"a b"`, `'a b'` or a bare word.
    /// @param text The source from the value on, up to the end of the line.
    /// @return The value as an expression, or `…` if that is not certain.
    [[nodiscard]] std::string valueExpression(std::string_view text)
    {
        constexpr auto Unknown = std::string_view { "…" };
        auto const isQuoted = text.starts_with('"') || text.starts_with('\'');
        auto const quote = isQuoted ? text.find(text.front(), 1) : std::string_view::npos;
        if (isQuoted && quote == std::string_view::npos)
            return std::string { Unknown };
        auto const value =
            text.substr(0, isQuoted ? quote + 1 : std::min(text.find_first_of(" \t"), text.size()));
        auto const rest = text.substr(value.size());
        auto const isWhole = rest.empty() || rest.starts_with(' ') || rest.starts_with('\t');
        if (!isWhole || value.size() > MaxRepeatedCode)
            return std::string { Unknown };
        if (!isQuoted && (value.starts_with('~') || value.contains(":~") || value.contains('$')))
        {
            auto const word = readShellWord(value, { .role = ShellWordRole::Value });
            return word && word->length == value.size()
                       ? writtenInFile(*word, VariableOrigin::Environment).value_or(std::string { Unknown })
                       : std::string { Unknown };
        }
        // What is special in one of the notations would make the other one mean something else.
        auto const inside = isQuoted ? value.substr(1, value.size() - 2) : value;
        auto const isSpecial =
            inside.find_first_of(isQuoted ? "$`\\" : "`\"'()|&;<>") != std::string_view::npos;
        if (isSpecial && !value.starts_with('\''))
            return std::string { Unknown };
        return isQuoted ? std::string { value } : quotedText(value);
    }

    /// @return Whether a `\` in a bare word stands before something that a shell would then read as text.
    [[nodiscard]] bool hasEscape(std::string_view word) noexcept
    {
        auto const backslash = word.find('\\');
        return backslash != std::string_view::npos
               && (backslash + 1 == word.size()
                   || !(isLetter(word[backslash + 1]) || isDigit(word[backslash + 1])));
    }

    /// What to do with a `\` at the end of a line.
    constexpr auto ContinuationHint =
        std::string_view { "leave the '\\' out, and indent the next line to continue the command" };

    /// @param hint What to write instead of a word.
    /// @param isContinued Whether a `\` at the end of the line follows the word.
    /// @return It with what to do about that.
    [[nodiscard]] std::string withContinuation(std::string hint, bool isContinued)
    {
        return isContinued && !hint.empty() ? std::format("{}; {}", hint, ContinuationHint) : hint;
    }

    /// @param source The source from the start of an argument with a backslash on, up to the end of the line.
    /// @param context How to read the argument.
    /// @return What to write instead, or nothing if that is not certain.
    [[nodiscard]] std::optional<std::string> backslashHint(std::string_view source,
                                                           ShellWordContext const& context)
    {
        auto const word = readShellWord(source, context);
        if (!word)
            return std::nullopt;
        auto hint = hintFor(*word);
        if (hint.empty() || !word->isContinued)
            return hint.empty() ? std::nullopt : std::optional { std::move(hint) };
        if (source.substr(0, word->length).find_first_of("\\\"'") == std::string_view::npos)
            return std::string { ContinuationHint };
        return hint + ", and indent the next line to continue the command";
    }

    /// @param source The source from the start of an argument with a backslash on, up to the end of the line.
    /// @return Whether quotes around all of it would change more than the backslash.
    [[nodiscard]] bool hasOtherSyntax(std::string_view source) noexcept
    {
        auto isEscaped = false;
        for (auto const character: source)
        {
            if (std::exchange(isEscaped, false))
                continue;
            if (std::string_view { " \t|&;<>()" }.contains(character))
                return false;
            if (std::string_view { "~*?[{$`\"'" }.contains(character))
                return true;
            isEscaped = character == '\\';
        }
        return false;
    }

    /// @param part What a word is that a shell would divide at blanks after it has replaced it.
    /// @return What a hint has to say about that.
    [[nodiscard]] std::string_view noteFor(CommandPart part) noexcept
    {
        return part == CommandPart::Argument ? " (passed as one argument)" : "";
    }

    /// @param token A `$NAME` or `${NAME}` in a command.
    /// @param source The source from the start of its word on, up to the end of the line.
    /// @param offset Where the token stands in the source.
    /// @param part What the word is.
    /// @param context How to read the word.
    [[nodiscard]] std::string variableHint(SyntaxToken const& token,
                                           std::string_view source,
                                           std::size_t offset,
                                           CommandPart part,
                                           ShellWordContext const& context)
    {
        auto const word = readShellWord(source, context);
        auto const isKnown = word && word->length > offset;
        auto const isAlone =
            isKnown && word->pieces.size() == 1 && word->pieces.front().kind == ShellPieceKind::Variable;
        if (isKnown && (!isAlone || part == CommandPart::Program))
            if (auto hint = hintFor(*word); !hint.empty())
                return withContinuation(std::move(hint), word->isContinued);
        auto const expressionFor = [&](VariableOrigin origin) {
            auto const value = variableExpression(token.text, origin);
            return isAlone && part != CommandPart::Program ? std::format("({})", value)
                                                           : std::format("$\"…{{{}}}…\"", value);
        };
        auto const hint =
            originHint(canBeInFile(token.text) ? expressionFor(VariableOrigin::File) : std::string {},
                       expressionFor(VariableOrigin::Environment));
        return withContinuation(std::format("{}{}", hint, isAlone ? noteFor(part) : ""),
                                isKnown && word->isContinued);
    }

    /// @param source The source from the start of a word like `it's` on, up to the end of the line.
    /// @param offset Where the `'` stands in the source.
    /// @param context How to read the word.
    /// @return What to write instead, or nothing if the `'` is probably no apostrophe.
    [[nodiscard]] std::optional<std::string> apostropheHint(std::string_view source,
                                                            std::size_t offset,
                                                            ShellWordContext context)
    {
        context.apostrophe = Apostrophe::Text;
        auto const word = readShellWord(source, context);
        auto const written = source.substr(0, word ? word->length : 0);
        auto const isApostrophe = written.size() > offset && std::ranges::count(written, '\'') == 1
                                  && !written.ends_with('\'')
                                  && written.find_first_of("\"\\$`") == std::string_view::npos;
        auto hint = isApostrophe ? hintFor(*word) : std::string {};
        return hint.empty() ? std::nullopt
                            : std::optional { withContinuation(std::move(hint), word->isContinued) };
    }

    /// @param source The source from a `$(` or a backtick in a command on, up to the end of the line.
    /// @param offset Where it stands in its word.
    /// @param part What the word is that it stands in.
    /// @param context How to read the word.
    /// @return What to write instead; empty if there is no command in it.
    [[nodiscard]] std::string substitutionHint(std::string_view source,
                                               std::size_t offset,
                                               CommandPart part,
                                               ShellWordContext const& context)
    {
        auto const found = readSubstitution(source, SubstitutionPlace::Code);
        if (found.expression.empty())
            return {};
        auto const isAlone = endsWord(found.behind, context) && !found.behind.starts_with('(');
        if (offset > 0 || !isAlone)
            return std::format("write $\"…{{{}}}…\"", found.expression);
        return withContinuation(part == CommandPart::Program
                                    ? std::format("write $\"{{{}}}\"", found.expression)
                                    : std::format("write ({}){}", found.expression, noteFor(part)),
                                found.behind == "\\");
    }

    /// What a hint for a function says if the name in front of a text can be a program.
    constexpr auto ProgramNote = std::string_view { "; a program needs a '&' in front of its name" };

    /// The characters between the words of an expression.
    constexpr auto WordSeparators = std::string_view { " \t([{;," };

    /// Takes the last word off a text, and the blanks behind it.
    /// @return The word; empty if a separator stands at the end.
    [[nodiscard]] std::string_view takeLastWord(std::string_view& text) noexcept
    {
        auto const trimmed = text.substr(0, text.find_last_not_of(" \t") + 1);
        auto const start = trimmed.find_last_of(WordSeparators) + 1; // 0 if there is none
        text = trimmed.substr(0, start);
        return trimmed.substr(start);
    }

    /// @param text The text in front of a word.
    /// @return Whether it ends with a name, an option or a string, which the word would be an argument
    ///         behind; not with an operator or a reserved word such as `then`.
    [[nodiscard]] bool endsWithWord(std::string_view text) noexcept
    {
        auto const word = takeLastWord(text);
        if (word.empty())
            return false;
        auto const last = word.back();
        return isLetter(last) || isDigit(last) ? !isNameText(word) || canBeInFile(word)
                                               : std::string_view { "_\"'" }.contains(last);
    }

    /// @param text What follows a word on its line.
    /// @return Whether it starts with an option, a name or a string, as in a command; not with an operator or
    ///         a reserved word.
    [[nodiscard]] bool hasWordAtStart(std::string_view text) noexcept
    {
        auto const start = text.find_first_not_of(" \t");
        if (start == 0 || start == std::string_view::npos)
            return false;
        auto const rest = text.substr(start);
        auto const word = rest.substr(0, rest.find_first_of(" \t()[]{};,"));
        if (word.empty() || word.starts_with("//"))
            return false;
        if (word.front() == '-')
        {
            auto const option = word.substr(std::min(word.find_first_not_of('-'), word.size()));
            return !option.empty() && isLetter(option.front());
        }
        if (isNameText(word))
            return canBeInFile(word);
        return isLetter(word.front()) || std::string_view { "\"'/.~$" }.contains(word.front());
    }
} // namespace

/// @param part What a word of the current command is.
/// @return How a shell would read it.
ShellWordContext Parser::wordContext(CommandPart part) const noexcept
{
    return { .role = part == CommandPart::Program ? ShellWordRole::Program : ShellWordRole::Argument,
             .closer = _layout.closer,
             .lastComma =
                 _layout.surrounding == Surrounding::Statement ? LastComma::Text : LastComma::Separator };
}

/// Fails if the current token has no meaning in a command.
/// @param command The command so far.
void Parser::checkCommandToken(CommandExpr const& command)
{
    if (isBoundary(peek()))
        return;
    auto const& token = peek();
    if (startsMarkedCommand())
    {
        // Only in brackets, where the start of a line does not end what stands above it.
        fail(token.range,
             "a '&' at the start of a line starts another command, but the one above it has not ended",
             "put each command in parentheses, with a ';' between the elements of a list");
        return;
    }
    if (auto const* const foreign = findRow(ForeignOperators, token.kind, &ForeignOperator::kind))
    {
        auto const message = foreign->message == NoMeaning
                                 ? std::format("{} has no meaning in a command", describe(token))
                                 : forDialect(std::string { foreign->message });
        auto hint = std::string { foreign->hint };
        if (at(Token::Semicolon) && runsOther(command))
            hint = "write \";\" to pass it to the program";
        else if (at(Token::Ampersand) && token.hasSpaceBefore
                 && endsCommand(_cursor.restOfLine(token.range).substr(1), _layout.closer))
            hint = _dialect == Dialect::Prompt ? "leave the '&' out; only a command that is not inside of "
                                                 "something runs in the background"
                                               : "leave the '&' out; files have no jobs in the background";
        fail(token.range, message, std::move(hint));
        return;
    }
    auto const word = wordOf(command, token);
    static_cast<void>(failForeignPart(word.part, word.start));
}

/// Fails if the current token can stand nowhere in a command, or if it is something that a shell would
/// replace.
/// @param part What a word would be there.
/// @param start Where the word starts that the token belongs to.
/// @return Whether it did.
bool Parser::failForeignPart(CommandPart part, SourceRange const& start)
{
    constexpr auto Kinds = std::array {
        Token::DollarName, Token::DollarBraceName, Token::DollarRndOpen, Token::Backtick, Token::Invalid
    };
    auto const& token = peek();
    // Most commands end here without a mistake, and the line can be long.
    if (!std::ranges::contains(Kinds, token.kind))
        return failInvalidToken();
    auto const source = _cursor.restOfLine(token.range);
    auto const argument = _cursor.restOfLine(start);
    // A string in the word can have begun on a line above. Then nothing is known about the word.
    auto const offset = argument.size() - (start.line == token.range.line ? source.size() : 0);
    if (at(Token::DollarName) || at(Token::DollarBraceName))
        return failInvalidToken(variableHint(token, argument, offset, part, wordContext(part)));
    if (at(Token::Backtick) && _dialect == Dialect::Prompt)
        return failInvalidToken(backtickHint(source));
    if (at(Token::DollarRndOpen) || at(Token::Backtick))
        return failInvalidToken(substitutionHint(source, offset, part, wordContext(part)));
    if (auto const string = readDollarString(source))
        return failInvalidToken(std::format(
            "write {} instead of {}", quotedText(string->text), source.substr(0, string->length)));
    if (at(Token::Invalid) && offset > 0 && source.starts_with('\''))
        return failInvalidToken(apostropheHint(argument, offset, wordContext(part)));
    return failInvalidToken();
}

/// @param function The name of a function; empty if there is none.
/// @param text The source from a word behind it on that has no quotes, up to the end of the line.
/// @return How to write the word as a text. If the name can also be meant as a program, or more words follow,
///         what a program needs, too.
std::string Parser::textHint(std::string_view function, std::string_view text)
{
    constexpr auto Unknown = std::string_view { "\"…\"" };
    auto word = text.substr(0, text.find_first_of(" \t()[]{};'\"`<>|\\"));
    // One at the end separates the word from what follows.
    word = word.substr(0, word.find_last_not_of(',') + 1);
    auto const behind = text.substr(word.size());
    // A closing bracket or a separator does not belong to it, but behind anything else it goes on.
    auto const isWhole = behind.empty() || std::string_view { " \t)]},;|" }.contains(behind.front());
    auto const isReplaced = word.starts_with('~') || word.contains('$');
    auto written = std::string { Unknown };
    if (isWhole && word.size() <= MaxRepeatedCode)
        written = isReplaced ? valueExpression(word) : quotedText(word);
    auto const isCall = std::ranges::contains(TextFunctions, function) && !hasWordAtStart(behind);
    return std::format("write {}{}{}{}",
                       function,
                       function.empty() ? "" : " ",
                       written,
                       isCall || function.empty() ? std::string_view {} : ProgramNote);
}

/// @return What to write if the current token is the `:` of an address such as `https://…` that has no
///         quotes; empty if it is another one.
std::string Parser::addressHint() const
{
    auto const& scheme = _cursor.previousRange();
    auto const source = _cursor.restOfLine(scheme);
    auto const name = source.substr(0, source.find(':'));
    if (!at(Token::Colon) || scheme.line != peek().range.line || !isVariableName(name)
        || !source.substr(name.size()).starts_with("://"))
        return {};
    auto before = _cursor.restOfLine({ .line = scheme.line, .column = 1 });
    before.remove_suffix(source.size());
    auto const function = takeLastWord(before);
    // With another word in front of it, it is an argument, as in `git clone https://…`.
    if (endsWithWord(function) && endsWithWord(before))
        return std::format("{}{}", textHint({}, source), ProgramNote);
    return textHint(isVariableName(function) && canBeInFile(function) ? function : std::string_view {},
                    source);
}

/// @param variable The name in `NAME=value` in front of a program.
/// @param value The source from the value on, up to the end of the line.
/// @return What to write instead; empty if that is not certain.
std::string Parser::assignmentHint(std::string_view variable, std::string_view value)
{
    auto const word = value.substr(0, value.find_first_of(" \t"));
    if (!value.starts_with('"') && !value.starts_with('\'') && hasEscape(word))
        return {};
    return std::format("write & {{ {} = {} }} program", shownCode(variable), valueExpression(value));
}

/// @param binding What stands behind `export`.
/// @return How to write it in a file.
std::string Parser::exportInFileHint(std::string_view binding)
{
    auto const equals = binding.find('=');
    if (equals == std::string_view::npos || !isVariableName(binding.substr(0, equals)))
        return "write let export NAME = \"value\"";
    return std::format("write let export {} = {}",
                       shownCode(binding.substr(0, equals)),
                       valueExpression(binding.substr(equals + 1)));
}

/// Fails if a bare word contains something that a shell would read differently.
/// @param token The word.
/// @param position Where it stands in the argument.
/// @param start Where the argument starts.
/// @param part What the argument is.
void Parser::checkWord(SyntaxToken const& token,
                       WordPosition position,
                       SourceRange const& start,
                       CommandPart part)
{
    auto const mistake = findWordMistake(token.text, position, _dialect);
    if (!mistake)
        return;
    if (mistake->kind == WordMistakeKind::Escape)
    {
        failEscape(token, position, part, *mistake);
        return;
    }
    auto hint = std::string { mistake->hint };
    if (mistake->kind == WordMistakeKind::Backslash)
    {
        auto const source = _cursor.restOfLine(start);
        if (hasEscapeInPattern(source))
            hint =
                "write the arguments one by one, those with special characters in single quotes; no part of "
                "'{a,b}' and '[a-z]' can have quotes or a '\\'";
        else if (hasOtherSyntax(source))
            hint =
                "put only the part with the '\\' in single quotes, since '~' and patterns are text there; in "
                "a path, '/' works on every system";
        hint = backslashHint(source, wordContext(part)).value_or(hint);
    }
    fail(token.range, std::string { mistake->message }, std::move(hint));
}

} // namespace endo::frontend::syntax
