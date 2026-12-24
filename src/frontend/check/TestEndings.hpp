// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <map>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/check/Endings.hpp>
#include <frontend/check/TestInference.hpp>

/// Shows what findEndings() finds in a program.
namespace endo::frontend::testing
{

/// A program, and what endingsIn() gives for it.
struct Sample
{
    std::string_view source;
    std::string_view expected;
};

[[nodiscard]] inline std::string_view toString(Ending ending)
{
    constexpr auto Names = std::to_array<std::string_view>({ "Shown", "WaitsForProof", "NotShown" });
    return Names.at(static_cast<std::size_t>(ending));
}

/// @return The functions and loops of a file in the order of their places, as in `gcd NotShown (b)` with the
///         measure in parentheses, separated by `, `.
[[nodiscard]] inline std::string textOf(TypedFile const& file, Endings const& endings)
{
    using Place = std::tuple<uint32_t, uint32_t>;
    auto found = std::map<Place, std::string> {};
    auto const add = [&](auto const& node, std::string_view name, EndingOf const& ending) {
        auto text = std::format("{} {}", name, toString(ending.ending));
        if (!ending.measure.empty())
            text += std::format(" ({})", ending.measure);
        found.emplace(Place { node.range.line, node.range.column }, std::move(text));
    };
    auto const visit = [&](this auto const& self, auto const& node) -> void {
        if (auto const function = endings.functions.find(node.id); function != endings.functions.end())
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Pattern>)
                add(node, std::get<syntax::NamePattern>(node.node).name, function->second);
        if (auto const loop = endings.loops.find(node.id); loop != endings.loops.end())
            add(node, "while", loop->second);
        syntax::forEachChild(node, self);
    };
    for (auto const& statement: file.resolved.file.statements)
        visit(*statement);
    auto text = std::string {};
    for (auto const& each: found | std::views::values)
        text += (text.empty() ? "" : ", ") + each;
    return text;
}

/// @return What repeats in a program, see textOf(), and then what is reported.
/// @param imported The modules that it imports.
[[nodiscard]] inline std::string endingsIn(std::string_view source, ModuleExports const& imported = {})
{
    auto const result = inferredWith(source, imported);
    if (!result.diagnostics.empty())
        return messages(result.diagnostics);
    auto reports = Reports {};
    auto const endings = findEndings(result.file, Catalogue::builtIn(), imported, reports);
    auto diagnostics = Diagnostics { "t.endo" };
    std::move(reports).moveTo(diagnostics);
    auto text = textOf(result.file, endings);
    if (!diagnostics.all().empty())
        text += "\n" + messages({ diagnostics.all().begin(), diagnostics.all().end() });
    return text;
}

inline void check(std::span<Sample const> samples)
{
    for (auto const& [source, expected]: samples)
    {
        CAPTURE(source);
        CHECK_THAT(endingsIn(source), Catch::Matchers::Equals(std::string { expected }));
    }
}

/// A record with a list of others of its kind.
inline constexpr auto Tree = std::string_view { "type Tree = { name: str; items: list<Tree> }\n" };

/// Like check(), with the type Tree in front of each program.
inline void checkWithTree(std::span<Sample const> samples)
{
    for (auto const& [source, expected]: samples)
    {
        CAPTURE(source);
        CHECK_THAT(endingsIn(std::string { Tree } + std::string { source }),
                   Catch::Matchers::Equals(std::string { expected }));
    }
}

} // namespace endo::frontend::testing
