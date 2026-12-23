// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <ranges>
#include <utility>

#include <frontend/Diagnostic.hpp>
#include <frontend/Utf8.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/ShellText.hpp>
#include <frontend/syntax/StringEscape.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The characters that end a word in a shell, unless they are quoted.
    constexpr auto WordEnds = std::string_view { " \t\n|&;<>()" };

    /// What a shell replaces in a word, or what may belong to something around the command.
    constexpr auto Replaced = std::string_view { "$`*?[]{}" };

    /// Braces without anything in them are text.
    constexpr auto EmptyBraces = std::string_view { "{}" };

    [[nodiscard]] bool isLetterOrDigit(char character) noexcept
    {
        return isLetter(character) || isDigit(character);
    }

    /// Takes the first characters off a text.
    [[nodiscard]] std::string_view takeFrom(std::string_view& text, std::size_t count) noexcept
    {
        auto const taken = text.substr(0, count);
        text.remove_prefix(taken.size());
        return taken;
    }

    /// Takes a string in quotes off a text that starts with it.
    /// @return What stands between the quotes, or nothing if it is not closed or a shell would replace
    /// something.
    [[nodiscard]] std::optional<std::string_view> takeQuoted(std::string_view& text)
    {
        auto const end = text.find(text.front(), 1);
        if (end == std::string_view::npos)
            return std::nullopt;
        auto const quoted = takeFrom(text, end + 1);
        auto const inside = quoted.substr(1, quoted.size() - 2);
        if (quoted.front() == '"' && inside.find_first_of("$`\\") != std::string_view::npos)
            return std::nullopt;
        return inside;
    }

    /// Takes `$NAME` or `${NAME}` off a text that starts with a `$`.
    /// @return The name, or nothing if something else stands there.
    [[nodiscard]] std::optional<std::string_view> takeVariable(std::string_view& text)
    {
        auto const isInBraces = text.starts_with("${");
        auto const rest = text.substr(isInBraces ? 2 : 1);
        auto const isPart = [](char character) {
            return isLetterOrDigit(character) || character == '_';
        };
        auto const name = rest.substr(
            0, static_cast<std::size_t>(std::ranges::distance(rest | std::views::take_while(isPart))));
        if (!isVariableName(name) || (isInBraces && !rest.substr(name.size()).starts_with('}')))
            return std::nullopt;
        text.remove_prefix(name.size() + (isInBraces ? 3 : 1));
        return name;
    }

    /// @return Whether code is correct on its own.
    [[nodiscard]] bool isCode(std::string code)
    {
        auto diagnostics = Diagnostics { {} };
        static_cast<void>(parse(std::move(code), {}, diagnostics));
        return !diagnostics.hasErrors();
    }
} // namespace

std::string quotedText(std::string_view text)
{
    auto const escaped = escapedText(text);
    auto const isControl = [](char character) {
        return static_cast<unsigned char>(character) < ' ';
    };
    if (escaped == text || text.contains('\'') || std::ranges::any_of(text, isControl))
        return std::format("\"{}\"", escaped);
    return std::format("'{}'", text);
}

std::optional<std::string> textOfShellWord(std::string_view source)
{
    if (source.starts_with('~'))
        return std::nullopt;
    auto result = std::string {};
    while (!source.empty() && !WordEnds.contains(source.front()))
    {
        auto const character = source.front();
        if (character == '\\')
        {
            if (source.size() == 1 || isLetterOrDigit(source[1]))
                return std::nullopt;
            result += source[1];
            source.remove_prefix(2);
        }
        else if (character == '"' || character == '\'')
        {
            auto const inside = takeQuoted(source);
            if (!inside)
                return std::nullopt;
            result += *inside;
        }
        else if (source.starts_with(EmptyBraces))
        {
            result += takeFrom(source, EmptyBraces.size());
        }
        else if (Replaced.contains(character))
        {
            return std::nullopt;
        }
        else
        {
            result += takeFrom(source, 1);
        }
    }
    return result;
}

std::optional<std::string> textOfDollarString(std::string_view source)
{
    constexpr auto Start = std::string_view { "$'" };
    if (!source.starts_with(Start))
        return std::nullopt;
    source.remove_prefix(Start.size());
    auto result = std::string {};
    while (!source.empty() && source.front() != '\'')
    {
        if (source.front() != '\\')
        {
            result += takeFrom(source, 1);
            continue;
        }
        auto const written = source.substr(1, 1);
        auto const* const escape =
            written.empty() ? nullptr : findRow(StringEscapes, written.front(), &StringEscape::written);
        // In a shell, `\$` and a backslash before a backtick are two characters.
        if (written != "'" && (escape == nullptr || std::string_view { "$`" }.contains(written)))
            return std::nullopt;
        result += escape != nullptr ? escape->is : written;
        source.remove_prefix(2);
    }
    return source.empty() ? std::nullopt : std::optional { std::move(result) };
}

std::string variableExpression(std::string_view name, VariableOrigin origin)
{
    // Not `?| ""`: with DIR not set, `rm -rf $DIR/x` would delete `/x`.
    return origin == VariableOrigin::File ? std::string { name }
                                          : std::format(R"(env "{}" ?| "default")", name);
}

std::optional<std::string> interpolationOf(std::string_view word, ShellWordRole role, VariableOrigin origin)
{
    auto result = std::string {};
    auto previous = ':'; // The start is a place for a home directory, too.
    auto isAtStart = true;
    while (!word.empty())
    {
        auto const character = word.front();
        auto const isHome =
            character == '~' && (isAtStart || (role == ShellWordRole::Assignment && previous == ':'));
        isAtStart = false;
        previous = character;
        if (isHome)
        {
            word.remove_prefix(1);
            // Other users have other homes.
            if (!word.empty() && word.front() != '/' && word.front() != ':')
                return std::nullopt;
            result += std::format("{{{}}}", variableExpression("HOME", VariableOrigin::Environment));
        }
        else if (character == '$')
        {
            auto const name = takeVariable(word);
            if (!name)
                return std::nullopt;
            result += std::format("{{{}}}", variableExpression(*name, origin));
        }
        else if (Replaced.contains(character) || WordEnds.contains(character)
                 || std::string_view { R"("'\)" }.contains(character))
        {
            return std::nullopt;
        }
        else
        {
            result += interpolatedText(takeFrom(word, 1));
        }
    }
    return std::format("$\"{}\"", result);
}

ShellSubstitution readSubstitution(std::string_view source, SubstitutionPlace place)
{
    constexpr auto MaxRepeatedCommand = std::size_t { 60 };
    constexpr auto Unknown = std::string_view { "(& command)?" };
    auto const isBacktick = source.starts_with('`');
    auto const ends = std::string_view { place == SubstitutionPlace::Code ? "\n" : "\"\n" };
    // Only the start matters, and the source can be long.
    source = source.substr(0, MaxRepeatedCommand + 3);
    auto const rest = source.substr(0, source.find_first_of(ends)).substr(isBacktick ? 1 : 2);
    auto const command = rest.substr(0, rest.find(isBacktick ? '`' : ')'));
    auto const isClosed = command.size() < std::min(rest.size(), MaxRepeatedCommand);
    if (isClosed && command.find_first_not_of(" \t") == std::string_view::npos)
        return {};
    // If there are others in it, this is not where it ends. In `$"…"`, a `{` starts a value there, but would
    // be text in the command.
    auto const special = std::string_view { place == SubstitutionPlace::Interpolated ? "($`{" : "($`" };
    auto expression = std::format("(& {})?", command);
    if (!isClosed || command.find_first_of(special) != std::string_view::npos)
        return { .expression = std::string { Unknown }, .isAlone = true };
    auto const behind = rest.substr(command.size() + 1);
    return { .expression = isCode(expression) ? std::move(expression) : std::string { Unknown },
             .isAlone = behind.empty() || WordEnds.contains(behind.front()) };
}

} // namespace endo::frontend::syntax
