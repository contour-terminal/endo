// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <typedtree/Tree.hpp>

namespace endo::engine
{

struct Outcome;

/// Lines of a file, from the first to the last one.
struct LineSpan
{
    uint32_t first = 0;
    uint32_t last = 0;
    bool operator==(LineSpan const&) const = default;
};

/// Why a session file stopped before its end.
enum class StopCause : uint8_t
{
    Failure, ///< An `Error` or a `None` left it, such as that of a command. A file can handle these.
    Other,   ///< A check failed, Ctrl-C ended it, or it could not go on.
};

/// Where a session file has stopped before its end.
struct StopPlace
{
    /// The statement that did not end: its first line, or all lines in question if that is not known. Zeros
    /// if the file could not even start, as after a module that failed.
    LineSpan at;
    /// The lines behind it that did not run. Functions there are not defined either, except for those in
    /// front of the next value.
    std::optional<LineSpan> skipped;
    std::string reason; ///< Why, if nobody has said it yet; else empty.
    StopCause cause {};
    bool operator==(StopPlace const&) const = default;
};

/// @param tree The tree of a session file.
/// @param outcome How it ended.
/// @return Where; nothing if it ran to its end or ended the shell, or if it has no statements.
[[nodiscard]] std::optional<StopPlace> stopPlaceOf(typedtree::Tree const& tree, Outcome const& outcome);

/// @param file The name of the file.
/// @param place Where it has stopped.
/// @return For example `init.endo stopped at line 3: 'make' failed with exit code 2`, without what was
///         skipped.
[[nodiscard]] std::string describeStop(std::string_view file, StopPlace const& place);

/// @return For example `lines 4 to 7 did not run`.
[[nodiscard]] std::string describeSkipped(LineSpan const& lines);

} // namespace endo::engine
