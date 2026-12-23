// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include <frontend/check/NameErrors.hpp>

namespace endo::frontend
{

void NameErrors::report(Diagnostics const& others, Diagnostics& diagnostics) const
{
    auto all = others.all() | std::ranges::to<std::vector>();
    for (auto const& [message, error]: _errors)
        all.push_back(
            { .severity = Severity::Error,
              .message = error.count == 1 ? message : std::format("{}, used {} times", message, error.count),
              .file = {},
              .range = error.range,
              .hint = error.hint });
    std::ranges::stable_sort(all, {}, [](Diagnostic const& diagnostic) {
        return std::pair { diagnostic.range.line, diagnostic.range.column };
    });
    for (auto& diagnostic: all)
        diagnostics.error(diagnostic.range, std::move(diagnostic.message), std::move(diagnostic.hint));
}

} // namespace endo::frontend
