// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/PropertyHints.hpp>
#include <frontend/check/TypeErrors.hpp>
#include <frontend/syntax/StringEscape.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend
{

namespace
{
    /// A word that has not become the case with the same letters.
    struct RenamedWord
    {
        std::string_view type;   ///< The type of the property.
        std::string_view before; ///< The word.
        std::string_view name;   ///< The case.
    };

    constexpr auto RenamedWords = std::to_array<RenamedWord>({
        { .type = "Prompt.Separator", .before = "none", .name = "Hidden" },
    });

    /// A property to whose text the shell added something. It does not add it to what a function gives.
    struct AddedText
    {
        std::string_view property; ///< The name of the property.
        std::string_view text;     ///< What was added.
    };

    constexpr auto AddedTexts = std::to_array<AddedText>({
        { .property = "Prompt.indicator", .text = " " },
    });

    [[nodiscard]] std::string quoted(std::string_view text)
    {
        return std::format("\"{}\"", syntax::escapedText(text));
    }

    /// @return The letters and digits of a word in lower case, which are the same in `two-line` and
    ///         `TwoLine`.
    [[nodiscard]] std::string lettersOf(std::string_view word)
    {
        auto letters = std::string {};
        for (auto const character: word)
            if (character >= 'A' && character <= 'Z')
                letters += static_cast<char>(character - 'A' + 'a');
            else if ((character >= 'a' && character <= 'z') || (character >= '0' && character <= '9'))
                letters += character;
        return letters;
    }

    /// @return The cases of the type of a property; none if it is no union.
    [[nodiscard]] std::vector<std::string_view> casesOf(ShellProperty const& property,
                                                        Catalogue const& catalogue)
    {
        auto const* const type = catalogue.findType(property.type);
        auto const* const choice = type == nullptr || type->declaration == nullptr
                                       ? nullptr
                                       : std::get_if<syntax::UnionDecl>(&type->declaration->definition);
        auto cases = std::vector<std::string_view> {};
        if (choice != nullptr)
            for (auto const& each: choice->cases)
                cases.emplace_back(each.name.name);
        return cases;
    }

    /// @return The case for a word; nothing if there is none.
    [[nodiscard]] std::optional<std::string> caseFor(ShellProperty const& property,
                                                     Catalogue const& catalogue,
                                                     std::string_view word)
    {
        auto const* const renamed = syntax::findRowIf(RenamedWords, [&](RenamedWord const& row) {
            return row.type == property.type && row.before == word;
        });
        auto const letters = lettersOf(renamed == nullptr ? word : renamed->name);
        auto const cases = casesOf(property, catalogue);
        auto const found = std::ranges::find(cases, letters, lettersOf);
        return found == cases.end() ? std::nullopt
                                    : std::optional { std::format("{}.{}", property.type, *found) };
    }

    /// @return What to write in place of a text; nothing if the property never took it.
    [[nodiscard]] std::optional<std::string> valueForText(ShellProperty const& property,
                                                          Catalogue const& catalogue,
                                                          std::string_view text)
    {
        if (property.type == "str")
            return quoted(text);
        if (property.form != PropertyForm::Function)
            return caseFor(property, catalogue, text);
        auto const* const added = syntax::findRow(AddedTexts, property.name, &AddedText::property);
        // Who writes it already knows that it is needed.
        auto const isMissing = added != nullptr && !text.ends_with(added->text);
        return std::format("fun () -> {}",
                           quoted(std::format("{}{}", text, isMissing ? added->text : std::string_view {})));
    }

    /// @return What to write in place of a value; nothing if it is no literal that the property took.
    [[nodiscard]] std::optional<std::string> valueFor(ShellProperty const& property,
                                                      Catalogue const& catalogue,
                                                      syntax::Expr const& value)
    {
        auto const& node = valueOf(value).node;
        if (auto const* const text = std::get_if<syntax::StringLit>(&node))
            return valueForText(property, catalogue, text->value);
        if (auto const* const number = std::get_if<syntax::NumberLit>(&node);
            number != nullptr && !number->unit && property.type == "i64")
            return number->text;
        if (auto const* const truth = std::get_if<syntax::BoolLit>(&node);
            truth != nullptr && property.type == "bool")
            return truth->value ? "true" : "false";
        return std::nullopt;
    }

    /// @return The names with commas, and `and` in front of the last one.
    [[nodiscard]] std::string listed(std::vector<std::string_view> const& names)
    {
        auto text = std::string { names.front() };
        for (auto const index: std::views::iota(std::size_t { 1 }, names.size()))
            std::format_to(
                std::back_inserter(text), "{}{}", index + 1 == names.size() ? " and " : ", ", names[index]);
        return text;
    }
} // namespace

std::string casesHint(ShellProperty const& property, Catalogue const& catalogue)
{
    auto const cases = casesOf(property, catalogue);
    return cases.empty() ? std::string {} : std::format("the cases are {}", listed(cases));
}

std::string hintForCase(std::string_view name, Catalogue const& catalogue)
{
    auto types = std::vector<std::string_view> {};
    for (auto const& property: ShellProperties)
        if (std::ranges::contains(casesOf(property, catalogue), name)
            && !std::ranges::contains(types, property.type))
            types.push_back(property.type);
    return types.size() == 1 ? std::format("write {}.{}", types.front(), name) : std::string {};
}

std::string hintForText(ShellProperty const& property, Catalogue const& catalogue, syntax::Expr const& value)
{
    if (auto const instead = valueFor(property, catalogue, value))
        return std::format("write {}", *instead);
    // An interpolated text.
    if (property.form == PropertyForm::Function)
        return "write 'fun () ->' in front of it";
    auto const cases = casesOf(property, catalogue);
    return cases.empty() ? std::string {}
                         : std::format("write a case, as in {}.{}; the cases are {}",
                                       property.type,
                                       cases.front(),
                                       listed(cases));
}

std::string hintForFormerName(ShellProperty const& property,
                              Catalogue const& catalogue,
                              syntax::Expr const* value,
                              PropertyAccess access)
{
    auto const isAssigned = value != nullptr && property.form != PropertyForm::ReadOnly;
    auto const isPossible =
        access == PropertyAccess::Full || (access == PropertyAccess::ReadOnly && !isAssigned);
    auto const instead = isAssigned ? valueFor(property, catalogue, *value) : std::nullopt;
    auto const isText = isAssigned && std::holds_alternative<syntax::StringLit>(valueOf(*value).node);
    auto const cases = isText && !instead ? casesOf(property, catalogue) : std::vector<std::string_view> {};
    auto text = std::string { property.name };
    if (instead)
    {
        text = std::format("{} <- {}", property.name, *instead);
    }
    else if (!cases.empty())
    {
        text = std::format(
            "{} <- {}.{}; the cases are {}", property.name, property.type, cases.front(), listed(cases));
    }
    return syntax::filled(isPossible ? "write {}" : "write in init.endo: {}", text);
}

} // namespace endo::frontend
