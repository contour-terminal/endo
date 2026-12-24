// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <ranges>
#include <string_view>
#include <utility>
#include <variant>

#include <frontend/Utf8.hpp>
#include <frontend/check/EffectScheme.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <ide/Documentation.hpp>
#include <ide/Members.hpp>
#include <ide/SignatureHelp.hpp>
#include <ide/SymbolType.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    /// A call around a place.
    struct FoundCall
    {
        syntax::Expr const* callee {}; ///< The function; never null.
        std::size_t argument = 0;      ///< The number of arguments in front of the one at the place.
    };

    /// @return Whether an expression has a text of its own, where a call around it is no longer of interest.
    [[nodiscard]] bool endsCall(syntax::Expr const& expr)
    {
        return std::holds_alternative<syntax::Block>(expr.node)
               || std::holds_alternative<syntax::Lambda>(expr.node)
               || std::holds_alternative<syntax::CommandExpr>(expr.node)
               || std::holds_alternative<syntax::StringLit>(expr.node);
    }

    [[nodiscard]] std::optional<FoundCall> callAt(Analysis const& analysis, SourcePosition position)
    {
        auto const isAround = [&](SourceRange const& range) {
            return startOf(range) <= position && position < endOf(range);
        };
        // A place in a comment is in a call too, if that goes on behind it.
        if (std::ranges::any_of(analysis.tree().comments, isAround, &syntax::Comment::range))
            return std::nullopt;
        for (auto const& node: analysis.nodesAt(position) | std::views::reverse)
        {
            auto const* const expr = std::get_if<syntax::Expr const*>(&node);
            if (expr == nullptr || endsCall(**expr))
                return std::nullopt;
            auto const* const call = std::get_if<syntax::Call>(&(*expr)->node);
            if (call == nullptr || position <= endOf(call->callee->range))
                continue;
            auto const behind = std::ranges::count_if(call->arguments, [&](syntax::ExprPtr const& argument) {
                return endOf(argument->range) < position;
            });
            return FoundCall { .callee = call->callee.get(), .argument = static_cast<std::size_t>(behind) };
        }
        return std::nullopt;
    }

    /// @return The type without the limits of its variables, which are not of interest for one parameter.
    [[nodiscard]] std::string textOf(Scheme type)
    {
        type.variables.clear();
        return toString(type);
    }

    /// @param name The name of a parameter; empty if it has none.
    /// @param type Its type.
    /// @return The parameter as it is written at a definition.
    [[nodiscard]] std::string parameterText(std::string_view name, std::string const& type)
    {
        if (!name.empty())
            return std::format("({}: {})", name, type);
        return type == "unit" ? std::string { "()" } : std::format("({})", type);
    }

    [[nodiscard]] std::optional<SignatureHelp> signatureOf(Analysis const& analysis, FoundCall const& call)
    {
        auto const* const name = analysis.nameAt(endOf(call.callee->range));
        if (name == nullptr || name->node != call.callee->id)
            return std::nullopt;
        auto const& symbol = *name->symbol;
        auto type = analysis.typeOf(symbol);
        // The cases of the language are known only where they are used.
        if (!type && name->node)
            type = analysis.typeOf(*name->node);
        if (!type)
            return std::nullopt;
        auto types = parametersOf(*type);
        if (types.empty())
            return std::nullopt;

        auto documentation = documentationOf(analysis, symbol);
        auto const& names = documentation.parameters;
        // What stands behind the last parameter with a name is the result, also if that is a function.
        if (!names.empty() && names.size() < types.size())
            types.resize(names.size());
        auto help = SignatureHelp {
            .label = symbol.name, .parameters = {}, .active = {}, .text = std::move(documentation.text)
        };
        for (auto const index: std::views::iota(std::size_t { 0 }, types.size()))
        {
            auto const written =
                index < names.size() ? std::string_view { names[index] } : std::string_view {};
            auto const parameter = parameterText(written, textOf(types[index]));
            help.label += " ";
            help.parameters.push_back({ .start = help.label.size(), .length = parameter.size() });
            help.label += parameter;
        }
        help.label += " : " + textOf(resultOf(*type, types.size()));
        if (auto const facts = analysis.factsOf(symbol); facts.type)
            if (auto const own =
                    effectsAtArgument(*type, *facts.type, static_cast<uint32_t>(types.size())).own;
                !own.empty())
                help.label += " uses " + typedtree::toString(own);

        // The value in front of the dot is an argument too.
        auto active = call.argument;
        auto const& members = analysis.typed().members;
        if (auto const member = members.find(call.callee->id);
            member != members.end() && active >= member->second.receiver)
            ++active;
        if (active < types.size())
            help.active = active;
        return help;
    }
} // namespace

std::optional<SignatureHelp> signatureHelpAt(SourceLines const& source,
                                             SourcePosition position,
                                             Examine const& examine)
{
    auto const at = source.offsetOf(position);
    auto const text = std::string_view { source.source() };
    auto const isInWord = [&](std::size_t offset) {
        return offset < text.size() && syntax::isNameCharacter(firstCharacterOf(text.substr(offset)).value);
    };
    // Behind a blank, the next argument is not there yet, and the call would end in front of it.
    auto withName = std::string { text };
    if (at > 0 && std::string_view { " \t\n(" }.contains(text[at - 1]) && !isInWord(at))
        withName.insert(at, CompletionName);
    auto const analysis = examine(std::move(withName));
    if (!analysis)
        return std::nullopt;
    return callAt(*analysis, position).and_then([&](FoundCall const& call) {
        return signatureOf(*analysis, call);
    });
}

} // namespace endo::ide
