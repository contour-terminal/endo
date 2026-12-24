// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <vector>

#include <frontend/Analysis.hpp>

/// The parts of a source that belong together: to fold them, and to select more and more around a place.
namespace endo::ide
{

/// What can be folded.
enum class FoldKind : uint8_t
{
    Code,    ///< A definition, an expression or a block.
    Comment, ///< A comment, or several below each other.
    Imports, ///< Several lines with `import` or `open`.
};

/// Lines of which only the first one stays when they are folded.
struct Fold
{
    uint32_t firstLine = 0; ///< Counted from 1.
    uint32_t lastLine = 0;  ///< The same.
    FoldKind kind {};       ///< What it is.
    auto operator<=>(Fold const&) const = default;
};

/// @param analysis A source.
/// @return What can be folded, in the order of the first lines. From each line at most one part starts, the
///         longest.
[[nodiscard]] std::vector<Fold> foldsOf(frontend::Analysis const& analysis);

/// @param analysis A source.
/// @param position A place in it.
/// @return The parts around the place, the smallest first, each larger than the one before it. The last one
///         is the whole text, so there is at least one.
[[nodiscard]] std::vector<frontend::SourceRange> selectionsAt(frontend::Analysis const& analysis,
                                                              frontend::SourcePosition position);

} // namespace endo::ide
