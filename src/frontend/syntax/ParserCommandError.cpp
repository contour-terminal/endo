// SPDX-License-Identifier: Apache-2.0
// What the parser says about parts of commands that only a shell understands.

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/CommandWord.hpp>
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

    /// @return Whether a command has an argument that starts another command, which a `;` ends.
    [[nodiscard]] bool runsOther(CommandExpr const& command)
    {
        auto const isOption = [](CommandArgument const& argument) {
            return argument.parts.size() == 1
                   && std::ranges::contains(CommandOptions, argument.parts[0].text);
        };
        auto const* const program = std::get_if<ProgramStage>(&command.stages.back());
        return program != nullptr && std::ranges::any_of(program->arguments, isOption);
    }

    /// Finds the end of a value that is written as in other shells: `"a b"`, `'a b'` or a bare word.
    /// @param text The source from the value on, up to the end of the line.
    /// @return The value as an expression, or `…` if that is not certain.
    [[nodiscard]] std::string valueExpression(std::string_view text)
    {
        constexpr auto Unknown = std::string_view { "…" };
        constexpr auto MaxLength = std::size_t { 60 };
        auto const isQuoted = text.starts_with('"') || text.starts_with('\'');
        auto const quote = isQuoted ? text.find(text.front(), 1) : std::string_view::npos;
        if (isQuoted && quote == std::string_view::npos)
            return std::string { Unknown };
        auto const value =
            text.substr(0, isQuoted ? quote + 1 : std::min(text.find_first_of(" \t"), text.size()));
        auto const rest = text.substr(value.size());
        auto const isWhole = rest.empty() || rest.starts_with(' ') || rest.starts_with('\t');
        if (!isWhole || value.size() > MaxLength)
            return std::string { Unknown };
        if (!isQuoted && (value.starts_with('~') || value.contains(":~") || value.contains('$')))
            return interpolationOf(value, ShellWordRole::Assignment, VariableOrigin::Environment)
                .value_or(std::string { Unknown });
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
    /// @return What to write instead, or nothing if that is not certain.
    [[nodiscard]] std::optional<std::string> backslashHint(std::string_view source)
    {
        auto const end = source.find_last_not_of(" \t");
        if (source.substr(0, end + 1).ends_with('\\') && !source.substr(0, end).contains(' '))
            return "leave the '\\' out, and indent the next line to continue the command";
        return textOfShellWord(source).transform(
            [](std::string const& text) { return std::format("write {}", quotedText(text)); });
    }

    /// @param token A `$NAME` or `${NAME}` in a command.
    /// @param word The word that it stands in.
    /// @param part What the word is.
    [[nodiscard]] std::string variableHint(SyntaxToken const& token, std::string_view word, CommandPart part)
    {
        // Brackets around the command can touch its last word.
        constexpr auto Closers = std::string_view { "]}\"" };
        auto const isWhole = std::ranges::any_of(
            std::array { std::format("${{{}}}", token.text), std::format("${}", token.text) },
            [&](std::string_view written) {
                return word.starts_with(written)
                       && word.find_first_not_of(Closers, written.size()) == std::string_view::npos;
            });
        auto const expressionFor = [&](VariableOrigin origin) {
            auto const value = variableExpression(token.text, origin);
            if (isWhole)
                return part == CommandPart::Program ? std::format("$\"{{{}}}\"", value)
                                                    : std::format("({})", value);
            return interpolationOf(word, ShellWordRole::Argument, origin)
                .value_or(std::format("$\"…{{{}}}…\"", value));
        };
        return std::format("write {} for a value of this file, or {} for the environment",
                           expressionFor(VariableOrigin::File),
                           expressionFor(VariableOrigin::Environment));
    }

    /// @param token A `$(` or a backtick in a command.
    /// @param source The source from there on, up to the end of the line.
    /// @param part What the word is that it stands in.
    /// @return What to write instead; empty if there is no command in it.
    [[nodiscard]] std::string substitutionHint(SyntaxToken const& token,
                                               std::string_view source,
                                               CommandPart part)
    {
        auto const found = readSubstitution(source, SubstitutionPlace::Code);
        auto const isStart = part == CommandPart::Program || token.hasSpaceBefore;
        if (found.expression.empty())
            return {};
        if (!isStart || !found.isAlone)
            return std::format("write $\"…{{{}}}…\"", found.expression);
        return part == CommandPart::Program ? std::format("write $\"{{{}}}\"", found.expression)
                                            : std::format("write ({})", found.expression);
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
        else if (at(Token::Ampersand) && token.hasSpaceBefore && _cursor.isLastOnLine(token.range))
            hint = "leave the '&' out; files have no jobs in the background";
        fail(token.range, message, std::move(hint));
        return;
    }
    static_cast<void>(failForeignPart(CommandPart::Argument));
}

/// Fails if the current token can stand nowhere in a command, or if it is something that a shell would
/// replace.
/// @param part What a word would be there.
/// @return Whether it did.
bool Parser::failForeignPart(CommandPart part)
{
    constexpr auto Kinds = std::array {
        Token::DollarName, Token::DollarBraceName, Token::DollarRndOpen, Token::Backtick, Token::Invalid
    };
    auto const& token = peek();
    // Most commands end here without a mistake, and the line can be long.
    if (!std::ranges::contains(Kinds, token.kind))
        return failInvalidToken();
    auto const source = _cursor.restOfLine(token.range);
    auto const word = _cursor.wordAround(token.range);
    if (at(Token::DollarName) || at(Token::DollarBraceName))
        return failInvalidToken(variableHint(token, word, part));
    if (at(Token::DollarRndOpen) || at(Token::Backtick))
        return failInvalidToken(substitutionHint(token, source, part));
    if (auto const text = textOfDollarString(source))
        return failInvalidToken(std::format(
            "write {} instead of {}", quotedText(*text), source.substr(0, source.find('\'', 2) + 1)));
    // An apostrophe in a word, as in `it's`.
    auto const isApostrophe = at(Token::Invalid) && !token.hasSpaceBefore && source.starts_with('\'')
                              && word.find('\'') + 1 < word.size() && std::ranges::count(word, '\'') == 1
                              && word.find_first_of("\"\\$`") == std::string_view::npos;
    return isApostrophe ? failInvalidToken(std::format("write {}", quotedText(word))) : failInvalidToken();
}

/// @param variable The name in `NAME=value` in front of a program.
/// @param value The source from the value on, up to the end of the line.
/// @return What to write instead; empty if that is not certain.
std::string Parser::assignmentHint(std::string_view variable, std::string_view value)
{
    auto const word = value.substr(0, value.find_first_of(" \t"));
    if (!value.starts_with('"') && !value.starts_with('\'') && hasEscape(word))
        return {};
    return std::format("write & {{ {} = {} }} program", variable, valueExpression(value));
}

/// Fails if a bare word contains something that a shell would read differently.
/// @param token The word.
/// @param position Where it stands in the argument.
/// @param start Where the argument starts.
void Parser::checkWord(SyntaxToken const& token, WordPosition position, SourceRange const& start)
{
    auto const mistake = findWordMistake(token.text, position);
    if (!mistake)
        return;
    auto hint = std::string { mistake->hint };
    if (mistake->kind == WordMistakeKind::Backslash)
        hint = backslashHint(_cursor.restOfLine(start)).value_or(hint);
    fail(token.range, std::string { mistake->message }, std::move(hint));
}

} // namespace endo::frontend::syntax
