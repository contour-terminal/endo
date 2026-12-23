// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Printer.hpp>
#include <frontend/syntax/Syntax.hpp>

/// Helpers for the tests of the parser.
namespace endo::frontend::syntax::testing
{

/// A source and what print() makes of it.
struct Sample
{
    std::string_view source;
    std::string_view printed;
};

/// A parsed source with everything that was reported.
struct Parsed
{
    File file;
    std::vector<Diagnostic> diagnostics;
};

/// Parses a source.
[[nodiscard]] inline Parsed parsed(std::string_view source)
{
    auto diagnostics = Diagnostics { "t.endo" };
    auto file = parse(std::string { source }, "t.endo", diagnostics);
    auto const all = diagnostics.all();
    return { .file = std::move(file), .diagnostics = { all.begin(), all.end() } };
}

/// The diagnostics as they are shown to the user, one after the other.
[[nodiscard]] inline std::string shown(Parsed const& result, std::string_view source)
{
    auto text = std::string {};
    for (auto const& diagnostic: result.diagnostics)
        text += formatDiagnostic(diagnostic, source);
    return text;
}

/// Appends the id of a node and those of all nodes below it.
/// @return Whether these nodes have places, and heights that are right.
template <typename Node>
[[nodiscard]] bool collectIds(Node const& node, std::vector<uint32_t>& ids)
{
    auto const& range = node.range;
    auto isSound = range.line > 0 && range.column > 0
                   && std::pair { range.line, range.column } <= std::pair { range.endLine, range.endColumn }
                   && node.height <= MaxDepth;
    ids.push_back(static_cast<uint32_t>(node.id));
    forEachChild(node, [&](auto const& child) {
        isSound = isSound && child.height < node.height && collectIds(child, ids);
    });
    return isSound;
}

/// Checks what holds for every tree: its nodes have places, are numbered from 0 without gaps, and are
/// not nested too deeply.
[[nodiscard]] inline bool isSound(File const& file)
{
    auto ids = std::vector<uint32_t> {};
    if (!std::ranges::all_of(file.statements, [&](auto const& root) { return collectIds(*root, ids); }))
        return false;
    std::ranges::sort(ids);
    return std::ranges::equal(ids, std::views::iota(uint32_t { 0 }, file.nodeCount));
}

/// What print() makes of a source, behind the diagnostics if there are any.
[[nodiscard]] inline std::string outcome(std::string_view source)
{
    auto const result = parsed(source);
    return shown(result, source) + print(result.file);
}

} // namespace endo::frontend::syntax::testing
