// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <frontend/check/Target.hpp>

namespace endo::frontend
{

/// Counts names, to know which ones are still to come.
class NameCounts
{
  public:
    /// Counts a name once more. The text must outlive this object.
    void add(std::string_view name) { ++_counts[name]; }

    /// Takes back one add().
    void remove(std::string_view name)
    {
        if (auto const found = _counts.find(name); found != _counts.end() && --found->second == 0)
            _counts.erase(found);
    }

    /// @return Whether a name was added more often than removed.
    [[nodiscard]] bool contains(std::string_view name) const { return _counts.contains(name); }

  private:
    std::unordered_map<std::string_view, std::size_t> _counts;
};

/// The names that are visible at a place inside a function, or in a block at the top level. The texts of the
/// names must outlive this object.
class LocalNames
{
  public:
    /// A visible name.
    struct Local
    {
        /// What it refers to; nothing if its definition has an error.
        std::optional<Target> target;
    };

    /// Starts a scope.
    void enter() { _scopes.push_back(_names.size()); }

    /// Ends the innermost scope and forgets its names.
    void leave();

    /// Adds a name to the innermost scope. It hides all others of that name.
    void bind(std::string_view name, std::optional<Target> target);

    /// @return The innermost one of that name, or null.
    [[nodiscard]] Local const* find(std::string_view name) const;

    /// @return All names, the innermost first. One can be there several times.
    [[nodiscard]] auto names() const { return _names | std::views::reverse; }

  private:
    std::unordered_map<std::string_view, std::vector<Local>> _locals; ///< By name, the innermost last.
    std::vector<std::string_view> _names;                             ///< In the order of bind().
    std::vector<std::size_t> _scopes; ///< The number of names in front of each open scope.
};

} // namespace endo::frontend
