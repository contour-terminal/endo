// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <ide/Documentation.hpp>
#include <ide/Hover.hpp>
#include <ide/Words.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// @return The words of the `let` around a definition in the file, as `let mut`.
    [[nodiscard]] std::string letOf(Analysis const& analysis, Symbol const& symbol)
    {
        auto text = std::string { "let" };
        if (!symbol.definition || symbol.definition->file != analysis.path())
            return text;
        for (auto const& node: analysis.nodesAt(startOf(symbol.definition->range)) | std::views::reverse)
        {
            auto const* const statement = std::get_if<syntax::Stmt const*>(&node);
            auto const* const let =
                statement == nullptr ? nullptr : std::get_if<syntax::Let>(&(*statement)->node);
            if (let == nullptr)
                continue;
            // In the order of the enums.
            constexpr auto Visibilities = std::to_array<std::string_view>({ "", " private", " export" });
            constexpr auto Kinds = std::to_array<std::string_view>({ "", " mut", " use", " manual" });
            text += Visibilities.at(static_cast<std::size_t>(let->visibility));
            text += Kinds.at(static_cast<std::size_t>(let->kind));
            text += let->recursion == syntax::Recursion::Recursive ? " rec" : "";
            break;
        }
        return text;
    }

    /// @return The type of a field, from that of a function that reads it.
    [[nodiscard]] Scheme resultOf(Scheme scheme)
    {
        if (auto const* const function = std::get_if<typedtree::FunctionType>(&scheme.types[scheme.type]))
            scheme.type = function->result;
        return scheme;
    }

    [[nodiscard]] std::string signatureOf(Analysis const& analysis,
                                          NameAt const& name,
                                          Documentation const& documentation)
    {
        auto const& symbol = *name.symbol;
        auto type = analysis.typeOf(symbol);
        if (type && symbol.kind == SymbolKind::Field)
            type = resultOf(*std::move(type));
        // The cases of the language are known only where they are used.
        if (!type && name.node)
            type = analysis.typeOf(*name.node);
        auto const typed = [&](std::string const& text) {
            return type ? std::format("{}: {}", text, toString(*type)) : text;
        };
        auto const owned =
            symbol.owner && !symbol.owner->name.empty() && symbol.owner->module != BuiltinModule
                ? std::format("{}.{}", symbol.owner->name, symbol.name)
                : symbol.name;
        switch (symbol.kind)
        {
            case SymbolKind::Local:
            case SymbolKind::Condition: return typed(symbol.name);
            case SymbolKind::Value:
            case SymbolKind::Function: return typed(letOf(analysis, symbol) + " " + symbol.name);
            case SymbolKind::Property: return typed("property " + symbol.name);
            case SymbolKind::Case: return typed("case " + owned);
            case SymbolKind::Field: return typed("field " + owned);
            case SymbolKind::Module: return "module " + symbol.name;
            case SymbolKind::Type:
                return documentation.declaration.empty() ? "type " + symbol.name : documentation.declaration;
        }
        return symbol.name;
    }

    /// @return Whether a place is in a comment, or in a string or word of a command, where nothing has the
    ///         meaning that it has elsewhere.
    [[nodiscard]] bool isPlainText(Analysis const& analysis, SourcePosition position)
    {
        auto const isAround = [&](SourceRange const& range) {
            return startOf(range) <= position && position < endOf(range);
        };
        if (std::ranges::any_of(analysis.tree().comments, isAround, &syntax::Comment::range))
            return true;
        auto const nodes = analysis.nodesAt(position);
        auto const* const inner = nodes.empty() ? nullptr : std::get_if<syntax::Expr const*>(&nodes.back());
        if (inner == nullptr)
            return false;
        if (std::holds_alternative<syntax::StringLit>((*inner)->node))
            return true;
        auto const* const command = std::get_if<syntax::CommandExpr>(&(*inner)->node);
        return command != nullptr && std::ranges::any_of(command->stages, [&](syntax::Stage const& stage) {
                   return std::visit([&](auto const& each) { return isAround(each.range); }, stage);
               });
    }

    /// Looks for the longest run of characters of a kind around a place.
    template <typename Predicate>
    [[nodiscard]] std::pair<SourceRange, std::string_view> runAt(SourceLines const& lines,
                                                                 SourcePosition position,
                                                                 Predicate const& belongs)
    {
        auto range =
            SourceRange { .line = position.line, .column = 1, .endLine = position.line, .endColumn = 1 };
        auto const line = lines.line(position.line);
        auto start = std::size_t { 0 };
        auto offset = std::size_t { 0 };
        while (offset < line.size())
        {
            auto const character = firstCharacterOf(line.substr(offset));
            auto const isPart = belongs(character.value);
            if (!isPart && range.endColumn >= position.column)
                break;
            offset += character.length;
            ++range.endColumn;
            if (!isPart)
            {
                start = offset;
                range.column = range.endColumn;
            }
        }
        if (position.column < range.column || position.column > range.endColumn)
            return { range, {} };
        return { range, line.substr(start, offset - start) };
    }

    [[nodiscard]] std::optional<Hover> hoverOfWord(Analysis const& analysis, SourcePosition position)
    {
        auto const isSign = [](char32_t character) {
            return std::u32string_view { U"|><=:@&?!*+-/%." }.contains(character);
        };
        for (auto const& [range, text]: { runAt(analysis.lines(), position, syntax::isNameCharacter),
                                          runAt(analysis.lines(), position, isSign) })
            // Its start tells what it is, since the place can be the one behind it.
            if (auto const* const word = findWord(text);
                word != nullptr && !isPlainText(analysis, startOf(range)))
                return Hover {
                    .range = range, .signature = {}, .effects = {}, .text = std::string { word->meaning }
                };
        return std::nullopt;
    }
} // namespace

std::optional<Hover> hoverAt(Analysis const& analysis, SourcePosition position)
{
    auto const* const name = analysis.nameAt(position);
    if (name == nullptr)
        return hoverOfWord(analysis, position);
    auto documentation = documentationOf(analysis, *name->symbol);
    return Hover { .range = name->range,
                   .signature = signatureOf(analysis, *name, documentation),
                   .effects = std::move(documentation.effects),
                   .text = std::move(documentation.text) };
}

std::string toMarkdown(Hover const& hover)
{
    auto parts = std::vector<std::string> {};
    if (!hover.signature.empty())
        parts.push_back(std::format("```endo\n{}\n```", hover.signature));
    if (!hover.effects.empty())
    {
        auto effects = std::string {};
        for (auto const& effect: hover.effects)
            effects += std::format("{}`{}`", effects.empty() ? "" : ", ", effect);
        parts.push_back("Uses " + effects);
    }
    if (!hover.text.empty())
    {
        auto text = std::string {};
        for (auto const line: hover.text | std::views::split('\n'))
        {
            constexpr auto Return = std::string_view { "@return " };
            auto const each = std::string_view { line };
            // A paragraph of its own.
            if (each.starts_with(Return))
                text += std::format("{}Returns: {}\n", text.empty() ? "" : "\n", each.substr(Return.size()));
            else
                text.append(each).append("\n");
        }
        text.pop_back();
        parts.push_back(std::move(text));
    }
    return parts | std::views::join_with(std::string_view { "\n\n" }) | std::ranges::to<std::string>();
}

} // namespace endo::ide
