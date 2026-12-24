// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <ranges>
#include <string>
#include <utility>

#include <frontend/Diagnostic.hpp>
#include <frontend/Fixes.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/EffectRules.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Modules.hpp>

/// Helpers for tests with programs that are about something else than effects.
namespace endo::frontend::testing
{

/// Completes the effects of a program as `endo check --fix` does. A program with another mistake stays as it
/// is, so that the mistake keeps its place.
/// @param source The program. Lines can be added in front of its first statement.
/// @param modules Finds its modules, which are not changed.
/// @param path Its path.
/// @return The program with all that it declares.
[[nodiscard]] inline std::string withEffects(std::string source,
                                             ModuleSource& modules,
                                             std::filesystem::path const& path)
{
    constexpr auto MostPasses = std::size_t { 10 };
    auto const isOtherMistake = [](Diagnostic const& each) {
        return each.severity == Severity::Error && each.fix.empty();
    };
    auto checker = Checker { builtInLibrary().catalogue, modules, EffectChecks::On };
    auto text = source;
    for ([[maybe_unused]] auto const pass: std::views::iota(std::size_t { 0 }, MostPasses))
    {
        auto const diagnostics = std::move(checker.check(text, path).front().diagnostics);
        if (std::ranges::any_of(diagnostics, isOtherMistake))
            return source;
        auto corrected = applyFixes(text, diagnostics);
        if (corrected == text)
            break;
        text = std::move(corrected);
    }
    return text;
}

} // namespace endo::frontend::testing
