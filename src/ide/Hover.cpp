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
#include <frontend/check/EffectScheme.hpp>
#include <frontend/check/OpenFacts.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <ide/Documentation.hpp>
#include <ide/Hover.hpp>
#include <ide/Words.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// Nothing at all would read as if there were none.
    constexpr auto EffectsNotKnown = std::string_view { "effects not known" };
    constexpr auto FurtherEffects = std::string_view { "may have further effects" };
    constexpr auto ConditionsNotKnown = std::string_view { "conditions not known" };
    constexpr auto EndingNotKnown = std::string_view { "whether it ends is not known" };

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

    /// The signature of something, and what the hover says about its effects beside it.
    struct Signature
    {
        std::string text;                 ///< See Hover::signature.
        std::vector<std::string> effects; ///< See Hover::effects.
        std::vector<std::string> remarks; ///< See Hover::remarks.
    };

    /// @return What stands in front of a name in its signature.
    [[nodiscard]] std::string frontOf(Analysis const& analysis, Symbol const& symbol)
    {
        switch (symbol.kind)
        {
            case SymbolKind::Local:
            case SymbolKind::Condition: return {};
            case SymbolKind::Value:
            case SymbolKind::Function: return letOf(analysis, symbol) + " ";
            case SymbolKind::Property: return "property ";
            case SymbolKind::Case: return "case ";
            case SymbolKind::Field: return "field ";
            case SymbolKind::Module: return "module ";
            case SymbolKind::Type: return "type ";
        }
        return {};
    }

    /// @return A line for each half of a property, and one for reading a variable, with what that does.
    [[nodiscard]] std::string accessorsOf(Symbol const& symbol, SymbolFacts const& facts)
    {
        auto text = std::string {};
        for (auto const& [word, half]: { std::pair { "get", &facts.get }, std::pair { "set", &facts.set } })
        {
            if (*half && !(*half)->own.empty())
                text += std::format("\n    {} uses {}", word, typedtree::toString((*half)->own));
            else if (*half && symbol.kind == SymbolKind::Property)
                text += std::format("\n    {}", word);
        }
        return text;
    }

    /// @param parameters The number of parameters of a function; 0 for a value.
    /// @return Whether a signature says something about the effects of the name itself, not only of functions
    ///         that it takes.
    [[nodiscard]] bool saysEffects(SymbolFacts const& facts, Scheme const& type, std::size_t parameters)
    {
        auto const hasOwn = [](std::optional<LatentEffects> const& half) {
            return half && !half->own.empty();
        };
        if (facts.hasUses || hasOwn(facts.get) || hasOwn(facts.set))
            return true;
        if (!facts.type || !std::holds_alternative<typedtree::FunctionType>(type.types[type.type]))
            return false;
        auto const last = static_cast<uint32_t>(std::max(parameters, std::size_t { 1 }));
        return !effectsAtArgument(type, *facts.type, last).own.empty();
    }

    /// @return What is said about effects that are open.
    [[nodiscard]] std::string_view textOfOpen(SymbolFacts const& facts,
                                              Scheme const& type,
                                              std::size_t parameters)
    {
        return facts.furtherEffects == Answer::Yes || saysEffects(facts, type, parameters) ? FurtherEffects
                                                                                           : EffectsNotKnown;
    }

    /// @return What the signature does not say. An ending is one of the effects: if some of these are open,
    ///         nothing is said about it.
    /// @param effects What is said about effects that are open; empty if none are.
    [[nodiscard]] std::vector<std::string> remarksOf(SymbolFacts const& facts, std::string_view effects)
    {
        auto remarks = std::vector<std::string> {};
        auto const add = [&](Answer answer, std::string_view yes, std::string_view notKnown) {
            if (mayBe(answer))
                remarks.emplace_back(answer == Answer::Yes ? yes : notKnown);
        };
        if (!facts.undeclared.empty())
            remarks.push_back(std::format("not declared: {}", typedtree::toString(facts.undeclared)));
        if (!effects.empty())
            remarks.emplace_back(effects);
        add(facts.conditions, HiddenConditions, ConditionsNotKnown);
        if (effects.empty() || facts.waitsForProof == Answer::Yes)
            add(facts.waitsForProof, EndingWaits, EndingNotKnown);
        return remarks;
    }

    /// Writes a signature with the effects, which were checked. It shows what is written, and besides what
    /// goes beyond that or is not known.
    /// @param front What stands in front of the name.
    /// @param type Its type; nothing if it is not known.
    [[nodiscard]] Signature withEffects(Analysis const& analysis,
                                        Symbol const& symbol,
                                        std::string front,
                                        std::string const& name,
                                        std::optional<Scheme> const& type,
                                        Documentation const& documentation)
    {
        auto facts = analysis.factsOf(symbol);
        // Of another file, letOf() does not know it.
        if (symbol.kind == SymbolKind::Value && facts.get && !facts.get->own.empty()
            && !front.contains(" mut "))
            front += "mut ";
        auto const accessors = accessorsOf(symbol, facts);
        if (!type)
            return { .text = front + name + accessors,
                     .effects = {},
                     .remarks = remarksOf(facts, EffectsNotKnown) };

        auto const arrows = countArrows(type->types, type->type);
        // A value without a function in it can have none, and to read it runs nothing.
        if (arrows == 0 && symbol.kind != SymbolKind::Property)
        {
            auto const isOpen = mayBe(facts.furtherEffects);
            facts.waitsForProof = facts.waitsForProof == Answer::Yes ? Answer::Yes : Answer::No;
            facts.type = EffectScheme { .arrows = {}, .shown = std::vector<uint32_t> {} };
            return { .text = front + declarationOf(name, *type, *facts.type, {}) + accessors,
                     .effects = {},
                     .remarks =
                         remarksOf(facts, isOpen ? textOfOpen(facts, *type, 0) : std::string_view {}) };
        }
        auto const isWhole = facts.type && facts.type->arrows.size() == arrows;
        if (!isWhole && arrows == 0)
            facts.type = EffectScheme { .arrows = {}, .shown = std::vector<uint32_t> {} };
        auto const canBeWritten = isWhole || arrows == 0;
        auto const isOpen = !canBeWritten || mayBe(facts.furtherEffects);
        auto const open = textOfOpen(facts, *type, documentation.parameters.size());
        return { .text = front
                         + (canBeWritten ? declarationOf(name, *type, *facts.type, documentation.parameters)
                                         : std::format("{}: {}", name, toString(*type)))
                         + accessors,
                 .effects = {},
                 .remarks = remarksOf(facts, isOpen ? open : std::string_view {}) };
    }

    [[nodiscard]] Signature signatureOf(Analysis const& analysis,
                                        NameAt const& name,
                                        Documentation const& documentation)
    {
        auto const& symbol = *name.symbol;
        auto const front = frontOf(analysis, symbol);
        if (symbol.kind == SymbolKind::Module || symbol.kind == SymbolKind::Type)
            return { .text =
                         documentation.declaration.empty() ? front + symbol.name : documentation.declaration,
                     .effects = documentation.effects,
                     .remarks = {} };
        auto type = analysis.typeOf(symbol);
        if (type && symbol.kind == SymbolKind::Field)
            type = resultOf(*std::move(type));
        // The cases of the language are known only where they are used.
        if (!type && name.node)
            type = analysis.typeOf(*name.node);
        auto const hasOwner = (symbol.kind == SymbolKind::Case || symbol.kind == SymbolKind::Field)
                              && symbol.owner && !symbol.owner->name.empty()
                              && symbol.owner->module != BuiltinModule;
        auto const full = hasOwner ? std::format("{}.{}", symbol.owner->name, symbol.name) : symbol.name;
        // A condition has no effects.
        if (analysis.effectChecks() == EffectChecks::On && symbol.kind != SymbolKind::Condition)
            return withEffects(analysis, symbol, front, full, type, documentation);
        return { .text = front + full + (type ? ": " + toString(*type) : ""),
                 .effects = documentation.effects,
                 .remarks = {} };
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
    auto signature = signatureOf(analysis, *name, documentation);
    signature.remarks.append_range(analysis.ownersOf(*name->symbol, documentation.parameters));
    return Hover { .range = name->range,
                   .signature = std::move(signature.text),
                   .effects = std::move(signature.effects),
                   .text = std::move(documentation.text),
                   .remarks = std::move(signature.remarks) };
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
    parts.append_range(hover.remarks);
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
