// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TestParser.hpp>

/// Helpers to check that what a hint suggests can be pasted.
namespace endo::frontend::syntax::testing
{

/// Finds where code ends that starts with a bracket or quote.
/// @param text The text from there on.
/// @return Its length, or nothing if it is not closed.
[[nodiscard]] inline std::optional<std::size_t> codeLength(std::string_view text)
{
    auto closers = std::string {}; // of what is open, the innermost last
    auto isEscaped = false;
    for (auto const index: std::views::iota(std::size_t { 0 }, text.size()))
    {
        auto const character = text[index];
        auto const inside = closers.empty() ? '\0' : closers.back();
        auto const isInString = inside == '"' || inside == '\'' || inside == '$';
        if (std::exchange(isEscaped, false))
            continue;
        if (character == '\\' && isInString && inside != '\'')
            isEscaped = true;
        else if (character == (inside == '$' ? '"' : inside))
            closers.pop_back();
        else if (character == '{' && inside == '$')
            closers += '}';
        else if (isInString)
            continue;
        else if (character == '"')
            closers += index > 0 && text[index - 1] == '$' ? '$' : '"';
        else if (character == '\'')
            closers += '\'';
        else if (character == '(')
            closers += ')';
        else if (character == '{')
            closers += '}';
        else if (character == '[')
            closers += ']';
        if (closers.empty() && character != '$')
            return index + 1;
    }
    return std::nullopt;
}

/// @param hint A hint.
/// @return The code in it: whatever starts with a bracket, a double quote, `$"` or `& {`. What stands in
///         single quotes is quoted by the hint, and not all of it is an expression.
[[nodiscard]] inline std::vector<std::string> codeIn(std::string_view hint)
{
    constexpr auto Starts = std::array<std::string_view, 6> { "$\"", "\"", "(", "{", "[", "& {" };
    constexpr auto Program = std::string_view { " program" };
    // A remark, not code.
    constexpr auto Note = std::string_view { " (passed as one argument)" };
    auto result = std::vector<std::string> {};
    auto isWordStart = true;
    while (!hint.empty())
    {
        if (hint.starts_with(Note))
        {
            hint.remove_prefix(Note.size());
            continue;
        }
        auto const isCode =
            isWordStart
            && std::ranges::any_of(Starts, [&](std::string_view start) { return hint.starts_with(start); });
        auto const isCommand = hint.starts_with("& {");
        auto const skipped = std::size_t { isCommand ? 2U : 0U };
        auto const length = isCode ? codeLength(hint.substr(skipped)) : std::nullopt;
        if (!length)
        {
            isWordStart = hint.front() == ' ';
            hint.remove_prefix(1);
            continue;
        }
        auto size = skipped + *length;
        if (hint.substr(size).starts_with('?'))
            ++size;
        if (isCommand && hint.substr(size).starts_with(Program))
            size += Program.size();
        auto code = std::string { hint.substr(0, size) };
        // `{x}` is a part of an interpolated string, `{ x = 1 }` is a record.
        if (code.starts_with('{') && !code.starts_with("{ ") && !code.starts_with("{{"))
            code = std::format("$\"{}\"", code);
        if (!code.starts_with("{{"))
            result.push_back(std::move(code));
        hint.remove_prefix(size);
        isWordStart = false;
    }
    return result;
}

/// @param code A part of a program.
/// @return What is wrong with it; empty if it is an expression, a type or a parameter.
[[nodiscard]] inline std::string mistakeInCode(std::string_view code)
{
    constexpr auto Contexts =
        std::array<std::string_view, 4> { "{}", "let x: {} = 1", "let f {} = 1", "type T = {}" };
    auto const errorsIn = [&](std::string_view pattern) {
        auto const source = filled(pattern, code);
        return shown(parsed(source), source);
    };
    auto const isRight =
        std::ranges::any_of(Contexts, [&](std::string_view context) { return errorsIn(context).empty(); });
    return isRight ? std::string {} : errorsIn(Contexts.front());
}

/// @param result A parsed source.
/// @return The code in the hints of its diagnostics that does not parse, with what is wrong; empty if there
/// is none.
[[nodiscard]] inline std::string brokenHints(Parsed const& result)
{
    constexpr auto Placeholder = std::string_view { "…" };
    auto text = std::string {};
    for (auto const& diagnostic: result.diagnostics)
    {
        for (auto code: codeIn(diagnostic.hint))
        {
            for (auto at = code.find(Placeholder); at != std::string::npos; at = code.find(Placeholder))
                code.replace(at, Placeholder.size(), "x");
            text += mistakeInCode(code);
        }
    }
    return text;
}

} // namespace endo::frontend::syntax::testing
