// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/NameErrors.hpp>

namespace endo::frontend
{

bool NameErrors::isForgiven(std::string_view name) const
{
    constexpr auto Try = std::string_view { "try" };
    return _forgiven.contains(name) || (name.starts_with(Try) && _forgiven.contains(name.substr(Try.size())));
}

void NameErrors::report(Diagnostics const& others, Diagnostics& diagnostics) const
{
    auto all = others.all() | std::ranges::to<std::vector>();
    for (auto const& [key, error]: _errors)
    {
        auto const& [name, message] = key;
        if (isForgiven(name))
            continue;
        all.push_back(
            { .severity = Severity::Error,
              .message = error.count == 1 ? message : std::format("{}, used {} times", message, error.count),
              .file = {},
              .range = error.range,
              .hint = error.hint });
    }
    std::ranges::stable_sort(all, {}, [](Diagnostic const& diagnostic) {
        return std::pair { diagnostic.range.line, diagnostic.range.column };
    });
    for (auto& diagnostic: all)
        if (diagnostic.severity == Severity::Warning)
            diagnostics.warning(diagnostic.range, std::move(diagnostic.message), std::move(diagnostic.hint));
        else
            diagnostics.error(diagnostic.range, std::move(diagnostic.message), std::move(diagnostic.hint));
}

} // namespace endo::frontend
