// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>

#include <frontend/syntax/PromptOperand.hpp>
#include <frontend/syntax/PromptText.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// The operators that a command would read as a redirect.
    constexpr auto RedirectLike = std::to_array<std::string_view>({ "<", ">", "<<", ">>" });

    /// The operators that alone are usual arguments of a program.
    constexpr auto ArgumentLike = std::to_array<std::string_view>({ "*", "..", "-" });

    /// @return Whether one of these characters stands at the start of a text.
    [[nodiscard]] bool startsWithOneOf(std::string_view text, std::string_view characters) noexcept
    {
        return !text.empty() && characters.contains(text.front());
    }

    /// @param behind What follows the name.
    /// @return Whether a name can be an operand.
    [[nodiscard]] bool isOperand(WordMeaning meaning, std::string_view behind, Operands operands) noexcept
    {
        auto const isUser = meaning.origin == WordOrigin::User;
        switch (operands)
        {
            case Operands::Numbers: return false;
            case Operands::UserValues:
                return isUser
                       && (meaning.kind == WordKind::Value
                           || (meaning.kind == WordKind::List && behind.starts_with('[')));
            case Operands::AllValues:
                return meaning.kind == WordKind::Value || meaning.kind == WordKind::List
                       || (meaning.kind == WordKind::Function && behind.starts_with('('));
        }
        return false;
    }
} // namespace

std::pair<std::string_view, WordMeaning> longestName(std::string_view text, WordScope const& scope)
{
    auto name = dottedName(text);
    while (!name.empty())
    {
        if (auto const meaning = scope.meaningOf(name); meaning.kind != WordKind::Unknown)
            return { name, meaning };
        auto const dot = name.rfind('.');
        name = name.substr(0, dot == std::string_view::npos ? 0 : dot);
    }
    return {};
}

std::string_view behindAccess(std::string_view text)
{
    while (true)
    {
        auto length = std::size_t { 0 };
        if (text.starts_with('.'))
            length = simpleName(text.substr(1)).size();
        else if (text.starts_with('['))
            length = findOutside(text.substr(1), [](auto rest) { return rest.starts_with(']'); }) + 1;
        if (length == 0)
            return text;
        text.remove_prefix(std::min(length + 1, text.size()));
    }
}

std::optional<std::string_view> behindCalculation(std::string_view text,
                                                  WordScope const& scope,
                                                  Operands operands)
{
    auto hasOperator = false;
    while (true)
    {
        if (hasOperator && startsWithOneOf(text, "(["))
            return text;
        if (hasOperator && startsWithString(text))
            return text;
        if (auto const length = numberLength(text); length > 0)
        {
            text.remove_prefix(length);
        }
        else
        {
            auto const [name, meaning] = longestName(text, scope);
            auto const behind = text.substr(name.size());
            if (name.empty() || !isOperand(meaning, behind, operands))
                return std::nullopt;
            text = behindAccess(behind);
        }
        if (wordOf(text).empty() || startsWithOneOf(text, "?,"))
            return hasOperator ? std::optional { text } : std::nullopt;
        auto const found = operatorOf(text);
        if (found.empty())
            return std::nullopt;
        text.remove_prefix(found.size());
        hasOperator = true;
    }
}

bool readsAsArgument(std::string_view text, WordScope const& scope)
{
    auto const found = operatorOf(text);
    auto const behind = withoutBlanks(text.substr(found.size()));
    if (std::ranges::contains(RedirectLike, found))
        return !behind.empty() && !startsWithString(behind) && !startsWithOneOf(behind, "([$-")
               && numberLength(behind) == 0 && longestName(behind, scope).first.empty();
    return std::ranges::contains(ArgumentLike, found) && (endsPart(behind) || startsWithOneOf(behind, "<>|"));
}

bool goesOnAsValue(std::string_view text, WordScope const& scope)
{
    auto const next = withoutBlanks(text);
    if (endsPart(next) || next.starts_with("|>"))
        return true;
    if (startsWithBlank(text))
        return !operatorBeforeBlank(next).empty() && !readsAsArgument(next, scope);
    if (startsWithOneOf(text, "?,"))
        return true;
    auto const found = operatorOf(text);
    return !found.empty() && !startsWithBlank(text.substr(found.size())) && !readsAsArgument(text, scope);
}

} // namespace endo::frontend::syntax
