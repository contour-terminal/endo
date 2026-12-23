// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace endo::frontend
{

/// Finds what somebody probably meant with a misspelt name.
class ClosestName
{
  public:
    /// @param name The misspelt name. For one with more than 64 characters nothing is found.
    explicit ClosestName(std::string_view name);

    /// Compares a name with the misspelt one. If several are equally close, the first one counts.
    /// @param candidate A known name.
    void consider(std::string_view candidate);

    /// @return The closest name; empty if none is close.
    [[nodiscard]] std::string const& best() const noexcept { return _best; }

  private:
    std::string_view _name;
    std::size_t _limit; ///< What the next name may differ in, plus one.
    std::string _best;
};

/// @param left A name.
/// @param right Another one.
/// @param limit A larger distance does not matter.
/// @return How many letters must be added, removed, replaced or swapped with the next one to turn one into
///         the other; more than `limit` if it is more.
[[nodiscard]] std::size_t distanceBetween(std::string_view left, std::string_view right, std::size_t limit);

} // namespace endo::frontend
