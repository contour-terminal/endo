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
    constexpr auto NoHereDocument = std::string_view { "'<<' is only available at the prompt" };
    constexpr auto InputHint = std::string_view { "read the input from a file with '<', or from a command" };

    constexpr auto ForeignOperators = std::array {
        ForeignOperator { .kind = Token::AmpAmp,
                          .message = "'&&' between commands is only available at the prompt",
                          .hint = "write each command on a line of its own; one that fails ends the rest" },
        ForeignOperator { .kind = Token::PipePipe,
                          .message = "'||' between commands is only available at the prompt",
                          .hint = "handle the error with 'try … with', or 'match (& command) with'" },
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

    /// @param source The source from the start of an argument with a backslash on, up to the end of the line.
    /// @param role What the argument is.
    /// @param closer The `]` or `}` that ends the command, if any.
    /// @return What to write instead, or nothing if that is not certain.
    [[nodiscard]] std::optional<std::string> backslashHint(std::string_view source,
                                                           ShellWordRole role,
                                                           char closer)
    {
        auto const word = readShellWord(source, { .role = role, .closer = closer });
        if (!word)
            return std::nullopt;
        auto hint = hintFor(*word);
        if (hint.empty() || !word->isContinued)
            return hint.empty() ? std::nullopt : std::optional { std::move(hint) };
        if (source.substr(0, word->length).find_first_of("\\\"'") == std::string_view::npos)
            return "leave the '\\' out, and indent the next line to continue the command";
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

    /// The words of a command, by what they are to a shell.
    constexpr auto roleOf(CommandPart part) noexcept
    {
        return part == CommandPart::Program ? ShellWordRole::Program : ShellWordRole::Argument;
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
    /// @param closer The `]` or `}` that ends the command, if any.
    [[nodiscard]] std::string variableHint(
        SyntaxToken const& token, std::string_view source, std::size_t offset, CommandPart part, char closer)
    {
        auto const word = readShellWord(source, { .role = roleOf(part), .closer = closer });
        auto const isKnown = word && word->length > offset;
        auto const isAlone =
            isKnown && word->pieces.size() == 1 && word->pieces.front().kind == ShellPieceKind::Variable;
        if (isKnown && (!isAlone || part == CommandPart::Program))
            if (auto hint = hintFor(*word); !hint.empty())
                return hint;
        auto const expressionFor = [&](VariableOrigin origin) {
            auto const value = variableExpression(token.text, origin);
            return isAlone && part != CommandPart::Program ? std::format("({})", value)
                                                           : std::format("$\"…{{{}}}…\"", value);
        };
        auto const hint =
            originHint(canBeInFile(token.text) ? expressionFor(VariableOrigin::File) : std::string {},
                       expressionFor(VariableOrigin::Environment));
        return std::format("{}{}", hint, isAlone ? noteFor(part) : "");
    }

    /// @param source The source from the start of a word like `it's` on, up to the end of the line.
    /// @param offset Where the `'` stands in the source.
    /// @param role What the word is.
    /// @param closer The `]` or `}` that ends the command, if any.
    /// @return What to write instead, or nothing if the `'` is probably no apostrophe.
    [[nodiscard]] std::optional<std::string> apostropheHint(std::string_view source,
                                                            std::size_t offset,
                                                            ShellWordRole role,
                                                            char closer)
    {
        auto const word =
            readShellWord(source, { .role = role, .closer = closer, .apostrophe = Apostrophe::Text });
        auto const written = source.substr(0, word ? word->length : 0);
        auto const isApostrophe = written.size() > offset && std::ranges::count(written, '\'') == 1
                                  && !written.ends_with('\'')
                                  && written.find_first_of("\"\\$`") == std::string_view::npos;
        auto hint = isApostrophe ? hintFor(*word) : std::string {};
        return hint.empty() ? std::nullopt : std::optional { std::move(hint) };
    }

    /// @param source The source from a `$(` or a backtick in a command on, up to the end of the line.
    /// @param offset Where it stands in its word.
    /// @param part What the word is that it stands in.
    /// @return What to write instead; empty if there is no command in it.
    [[nodiscard]] std::string substitutionHint(std::string_view source, std::size_t offset, CommandPart part)
    {
        auto const found = readSubstitution(source, SubstitutionPlace::Code);
        if (found.expression.empty())
            return {};
        if (offset > 0 || !found.isAlone)
            return std::format("write $\"…{{{}}}…\"", found.expression);
        return part == CommandPart::Program ? std::format("write $\"{{{}}}\"", found.expression)
                                            : std::format("write ({}){}", found.expression, noteFor(part));
    }
} // namespace

/// Fails if the current token has no meaning in a command.
/// @param command The command so far.
void Parser::checkCommandToken(CommandExpr const& command)
{
    if (isBoundary(peek()))
        return;
    auto const& token = peek();
    if (auto const* const foreign = findRow(ForeignOperators, token.kind, &ForeignOperator::kind))
    {
        auto const message = foreign->message == NoMeaning
                                 ? std::format("{} has no meaning in a command", describe(token))
                                 : std::string { foreign->message };
        auto hint = std::string { foreign->hint };
        if (at(Token::Semicolon) && runsOther(command))
            hint = "write \";\" to pass it to the program";
        else if (at(Token::Ampersand) && token.hasSpaceBefore
                 && endsCommand(_cursor.restOfLine(token.range).substr(1), _layout.closer))
            hint = "leave the '&' out; files have no jobs in the background";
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
        return failInvalidToken(variableHint(token, argument, offset, part, _layout.closer));
    if (at(Token::Backtick) && _dialect == Dialect::Prompt)
        return failInvalidToken(backtickHint(source));
    if (at(Token::DollarRndOpen) || at(Token::Backtick))
        return failInvalidToken(substitutionHint(source, offset, part));
    if (auto const string = readDollarString(source))
        return failInvalidToken(std::format(
            "write {} instead of {}", quotedText(string->text), source.substr(0, string->length)));
    if (at(Token::Invalid) && offset > 0 && source.starts_with('\''))
        return failInvalidToken(apostropheHint(argument, offset, roleOf(part), _layout.closer));
    return failInvalidToken();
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
        if (hasOtherSyntax(source))
            hint =
                "put only the part with the '\\' in single quotes, since '~' and patterns are text there; in "
                "a path, '/' works on every system";
        hint = backslashHint(source, roleOf(part), _layout.closer).value_or(hint);
    }
    fail(token.range, std::string { mistake->message }, std::move(hint));
}

} // namespace endo::frontend::syntax
