// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/EffectInference.hpp>
#include <frontend/check/Ownership.hpp>
#include <frontend/check/Reports.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/TestInference.hpp>

/// Helpers for the tests of effects.
namespace endo::frontend::testing
{

/// A source with its effects.
struct Analysed
{
    Inferred source;
    EffectsOfFile effects;
};

/// @return Endings for which no `while` ends, and every function does.
[[nodiscard]] inline Endings loopsIn(syntax::File const& file)
{
    auto endings = Endings {};
    auto const visit = [&](this auto const& self, auto const& node) -> void {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Stmt>)
        {
            if (std::holds_alternative<syntax::While>(node.node))
                endings.loops.emplace(
                    node.id, EndingOf { .ending = Ending::NotShown, .range = node.range, .measure = {} });
            if (auto const* const let = std::get_if<syntax::Let>(&node.node))
                for (auto const& binding: let->bindings)
                    endings.straight.insert(binding.target->id);
        }
        syntax::forEachChild(node, self);
    };
    for (auto const& statement: file.statements)
        visit(*statement);
    return endings;
}

/// @return Who finishes the values in a file, without what is reported.
[[nodiscard]] inline Ownership ownershipOf(TypedFile const& file,
                                           Catalogue const& catalogue,
                                           ModuleExports const& imported)
{
    auto reports = Reports {};
    return findOwnership(
        { .file = file, .catalogue = catalogue, .imported = imported, .part = nullptr, .ownership = nullptr },
        reports);
}

[[nodiscard]] inline Analysed analysed(std::string_view source,
                                       ModuleExports const& imported = {},
                                       typedtree::FileKind kind = typedtree::FileKind::Script)
{
    auto file = inferredWith(source, imported, kind);
    INFO(source);
    INFO(messages(file.diagnostics));
    CHECK(file.diagnostics.empty());
    auto effects = inferEffects(file.file,
                                ownershipOf(file.file, Catalogue::builtIn(), imported),
                                loopsIn(file.file.resolved.file),
                                Catalogue::builtIn(),
                                imported);
    return { .source = std::move(file), .effects = std::move(effects) };
}

/// @return Effects as `console, net + 0 1`, with the numbers of parameters behind the `+`.
[[nodiscard]] inline std::string textOf(LatentEffects const& effects)
{
    auto text = effects.own.empty() && !effects.ofParameters.empty() ? std::string {} : toString(effects.own);
    if (!effects.ofParameters.empty())
        text += text.empty() ? "+" : " +";
    for (auto const parameter: effects.ofParameters)
        text += std::format(" {}", parameter);
    return text;
}

[[nodiscard]] inline syntax::NodeId nodeOf(Analysed const& file, std::string_view name)
{
    auto const& bindings = file.source.file.resolved.bindings;
    auto const binding = std::ranges::find(bindings, name, &ResolvedBinding::name);
    REQUIRE(binding != bindings.end());
    return binding->node;
}

/// @return The effects at each arrow of the type of a definition, with `; ` in between.
[[nodiscard]] inline std::string arrowsOf(Analysed const& file, std::string_view name)
{
    auto text = std::string {};
    for (auto const& arrow: file.effects.definitions.at(nodeOf(file, name)).arrows)
        text += std::format("{}{}", text.empty() ? "" : "; ", textOf(arrow));
    return text;
}

/// @return The type of a definition with its effects.
[[nodiscard]] inline std::string typeOf(Analysed const& file, std::string_view name)
{
    return toString(file.source.file.exports.at(std::string { name }),
                    file.effects.definitions.at(nodeOf(file, name)));
}

[[nodiscard]] inline std::string mainOf(Analysed const& file)
{
    return toString(file.effects.main.effects.own);
}

/// @return One line for each mismatch.
[[nodiscard]] inline std::string mismatchesOf(Analysed const& file)
{
    constexpr auto Kinds = std::to_array<std::string_view>(
        { "Argument", "Written", "Field", "Lazy", "Seq", "Condition", "TooLarge", "Text", "Kept" });
    auto text = std::string {};
    for (auto const& each: file.effects.mismatches)
        text += each.kind == EffectMismatch::Kind::Text
                        || (each.kind == EffectMismatch::Kind::Kept && each.given.empty())
                    ? std::format("{}:{} {} taker {}{}\n",
                                  each.range.line,
                                  each.range.column,
                                  Kinds.at(std::to_underlying(each.kind)),
                                  each.taker,
                                  each.what.empty() ? "" : " what " + each.what)
                    : std::format("{}:{} {} given {} allowed {}{}{}{}\n",
                                  each.range.line,
                                  each.range.column,
                                  Kinds.at(std::to_underlying(each.kind)),
                                  toString(each.given),
                                  toString(each.allowed),
                                  each.taker.empty() ? "" : " taker " + each.taker,
                                  each.what.empty() ? "" : " what " + each.what,
                                  each.helper.empty() ? "" : " helper " + each.helper);
    return text;
}

/// A script and what its top-level code does.
struct MainRow
{
    std::string_view source;
    std::string_view effects;
};

/// @param kind What kind of files the sources are.
inline void checkMain(std::vector<MainRow> const& rows,
                      typedtree::FileKind kind = typedtree::FileKind::Script)
{
    for (auto const& [source, effects]: rows)
    {
        INFO(source);
        auto const file = analysed(source, {}, kind);
        CHECK(mainOf(file) == effects);
        CHECK(toString(file.effects.main.complete) == effects);
        CHECK(mismatchesOf(file).empty());
    }
}

} // namespace endo::frontend::testing
