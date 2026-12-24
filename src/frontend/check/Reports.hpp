// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>

namespace endo::frontend
{

/// Collects what several walks through a file find, and puts it into the order of its places.
class Reports
{
  public:
    /// Reports an error, see Diagnostics::error().
    void error(SourceRange range, std::string message, std::string hint = {})
    {
        add(Severity::Error, range, std::move(message), std::move(hint));
    }

    /// Reports a warning, see Diagnostics::warning().
    void warning(SourceRange range, std::string message, std::string hint = {})
    {
        add(Severity::Warning, range, std::move(message), std::move(hint));
    }

    /// Reports something with a fix or with notes.
    /// @param diagnostic An error or a warning.
    /// @param notes More about it. They stay behind it.
    void add(Diagnostic diagnostic, std::vector<Diagnostic> notes = {})
    {
        _found.push_back({ .diagnostic = std::move(diagnostic), .notes = std::move(notes) });
    }

    /// @return The number of reports so far.
    [[nodiscard]] std::size_t count() const noexcept { return _found.size(); }

    /// Passes all reports on, in the order of their places. An error at a place where there is one already,
    /// from here or from an earlier check, is left out: it most likely comes from the same mistake.
    void moveTo(Diagnostics& diagnostics) &&
    {
        std::ranges::stable_sort(_found, {}, [](Report const& each) {
            return std::pair { each.diagnostic.range.line, each.diagnostic.range.column };
        });
        auto places = std::set<std::pair<uint32_t, uint32_t>> {};
        for (auto const& each: diagnostics.all())
            if (each.severity == Severity::Error)
                places.emplace(each.range.line, each.range.column);
        for (auto& [diagnostic, notes]: _found)
        {
            if (diagnostic.severity == Severity::Error
                && !places.emplace(diagnostic.range.line, diagnostic.range.column).second)
                continue;
            diagnostics.add(std::move(diagnostic));
            for (auto& note: notes)
                diagnostics.add(std::move(note));
        }
    }

  private:
    /// Something that was found, and more about it.
    struct Report
    {
        Diagnostic diagnostic;
        std::vector<Diagnostic> notes;
    };

    void add(Severity severity, SourceRange range, std::string message, std::string hint)
    {
        add({ .severity = severity,
              .message = std::move(message),
              .file = {},
              .range = range,
              .hint = std::move(hint) });
    }

    std::vector<Report> _found;
};

} // namespace endo::frontend
