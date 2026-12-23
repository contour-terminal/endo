// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file MistakeFormatter.hpp
/// @brief Shows a mistake with its place in the source. Knows only plain data, so whatever finds mistakes can
/// use it.

#include <core/tui/Theme.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace endo
{

/// How much a mistake weighs. Decides its color.
enum class MistakeWeight : uint8_t
{
    Error,
    Warning,
    Note,
};

/// The line of the source that a mistake is in.
struct MistakeLine
{
    std::string text;       ///< The line without its end. May not have anything in it that steers a terminal.
    std::size_t start = 0;  ///< With colors: how many characters are in front of the underlined ones.
    std::size_t length = 1; ///< With colors: how many characters are underlined.
    std::string marks;      ///< Without colors: goes under the line, as wide as that. Can be empty.
};

/// A mistake, or something that is worth knowing.
struct Mistake
{
    std::string label;                                ///< What it is, such as `error[syntax]`.
    MistakeWeight weight = MistakeWeight::Error;      ///< How much it weighs.
    std::string message;                              ///< What is wrong.
    std::string file;                                 ///< Where it is; if empty, the place is not shown.
    std::size_t line = 0;                             ///< The line, counted from 1.
    std::size_t column = 0;                           ///< The column, counted from 1.
    std::optional<MistakeLine> source = std::nullopt; ///< The line itself, if it is known.
    std::vector<std::string> hints;                   ///< What the user can do.
};

/// Gives each character of a line its color. Can give fewer colors than there are characters.
using LineColors = std::function<std::vector<core::tui::RgbColor>(std::string_view line)>;

/// Formats a mistake.
/// @param mistake The mistake.
/// @param colors Colors the line of the source. If empty, there are no colors at all, and marks under the
/// line
///        instead.
/// @return Some lines, the last one without its end.
[[nodiscard]] std::string formatMistake(Mistake const& mistake, LineColors const& colors);

} // namespace endo
