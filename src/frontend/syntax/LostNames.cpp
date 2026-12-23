// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <ranges>

#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// What the next name in the text is.
    enum class Expected : uint8_t
    {
        Other,      ///< Nothing that is defined.
        Definition, ///< Something that is defined.
        Case,       ///< A case of a union if it is capitalized.
        FirstCase,  ///< The same if a `|` follows, since it can also be the type that an alias stands for.
    };

    constexpr auto Definers = std::array<std::string_view, 4> { "let", "and", "type", "module" };
    constexpr auto Modifiers =
        std::array<std::string_view, 6> { "rec", "mut", "use", "manual", "private", "export" };

    [[nodiscard]] constexpr bool isUpper(char character) noexcept
    {
        return character >= 'A' && character <= 'Z';
    }

    /// @return Whether a character can stand in a name. Those beyond ASCII can.
    [[nodiscard]] constexpr bool isNameCharacter(char character) noexcept
    {
        return isUpper(character) || (character >= 'a' && character <= 'z')
               || (character >= '0' && character <= '9') || character == '_'
               || static_cast<unsigned char>(character) >= 0b1000'0000;
    }

    /// Takes the next word, or else one other character.
    [[nodiscard]] std::string_view takeWord(std::string_view& text)
    {
        auto const nameLength = std::ranges::distance(text | std::views::take_while(isNameCharacter));
        auto const length = std::max(std::size_t { 1 }, static_cast<std::size_t>(nameLength));
        auto const word = text.substr(0, length);
        text.remove_prefix(length);
        return word;
    }

    /// @return The part of a line in front of a `=` that is no part of another operator; empty if there is
    /// none.
    [[nodiscard]] std::string_view frontOfEqual(std::string_view line)
    {
        constexpr auto Operators = std::string_view { "=<>!" };
        auto const isAlone = [&](std::size_t at) {
            return (at == 0 || !Operators.contains(line[at - 1]))
                   && (at + 1 == line.size() || line[at + 1] != '=');
        };
        auto at = line.find('=');
        while (at != std::string_view::npos && !isAlone(at))
            at = line.find('=', at + 1);
        return at == std::string_view::npos ? std::string_view {} : line.substr(0, at);
    }

    /// Adds the names that a statement defines.
    struct NameCollector
    {
        std::vector<std::string>& names;

        void operator()(Let const& let) const
        {
            for (auto const& binding: let.bindings)
                forEachName(*binding.target, [this](Pattern const& pattern) {
                    names.push_back(std::get<NamePattern>(pattern.node).name);
                });
        }

        void operator()(PropertyDecl const& property) const { names.push_back(property.name.name); }

        void operator()(TypeDecl const& type) const
        {
            names.push_back(type.name.name);
            if (auto const* const cases = std::get_if<UnionDecl>(&type.definition))
                names.append_range(cases->cases | std::views::transform([](CaseDecl const& item) {
                                       return item.name.name;
                                   }));
        }

        void operator()(ModuleDecl const& module) const { names.push_back(module.name.name); }

        /// All others define nothing.
        template <typename Statement>
        void operator()(Statement const& /*statement*/) const
        {
        }
    };
} // namespace

std::vector<std::string> namesDefinedBy(Stmt::Node const& statement)
{
    auto names = std::vector<std::string> {};
    std::visit(NameCollector { names }, statement);
    return names;
}

std::vector<std::string> namesDefinedIn(std::string_view text)
{
    auto names = std::vector<std::string> {};
    auto front = frontOfEqual(text.substr(0, text.find('\n')));
    while (!front.empty())
        if (auto const word = takeWord(front); isNameCharacter(word.front()))
            names.emplace_back(word);

    auto expected = Expected::Other;
    auto firstCase = std::string_view {}; // waits for a `|`
    while (!text.empty())
    {
        auto const word = takeWord(text);
        auto const isSpace = word == " " || (word == "\n" && expected == Expected::FirstCase);
        if (isSpace || (expected == Expected::Definition && std::ranges::contains(Modifiers, word)))
            continue;
        auto const isBar =
            word == "|" && expected != Expected::Case && !text.starts_with('|') && !text.starts_with('>');
        if (isBar && !firstCase.empty())
            names.emplace_back(firstCase);
        auto const isDefiner = std::ranges::contains(Definers, word);
        if (isBar || isDefiner || word == "=")
            firstCase = {};

        if (expected == Expected::FirstCase && isUpper(word.front()))
            firstCase = word;
        else if (expected == Expected::Definition ? isNameCharacter(word.front())
                                                  : expected == Expected::Case && isUpper(word.front()))
            names.emplace_back(word);

        if (isDefiner)
            expected = Expected::Definition;
        else if (word == "=")
            expected = Expected::FirstCase;
        else
            expected = word == "|" && expected != Expected::Case ? Expected::Case : Expected::Other;
    }
    std::ranges::sort(names);
    names.erase(std::ranges::unique(names).begin(), names.end());
    return names;
}

} // namespace endo::frontend::syntax
