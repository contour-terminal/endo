// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// Here-documents and here-strings, which only the prompt has: rules D3 of docs/internals/prompt.md.
namespace endo::frontend::syntax
{

/// Whether the tabs at the start of the lines of a here-document are removed.
enum class TabHandling : uint8_t
{
    Keep,
    Remove, ///< `<<-`
};

/// Whether something is replaced in the lines of a here-document.
enum class HereExpansion : uint8_t
{
    Expanded,
    Literal, ///< The delimiter has quotes.
};

/// The word behind `<<`, which also ends the text.
struct HereDelimiter
{
    std::string text;           ///< The word, without quotes.
    HereExpansion expansion {}; ///< Whether something is replaced in the text.
    TabHandling tabs {};        ///< What happens to the tabs.
};

/// @param line A line of the text of a here-document whose end word has no quotes.
/// @return Whether a `\` at its end joins the next line to it, so that that one cannot be the end word.
[[nodiscard]] constexpr bool joinsNextLine(std::string_view line) noexcept
{
    auto const count = line.size() - (line.find_last_not_of('\\') + 1);
    return count % 2 == 1;
}

/// @param rest The source from the delimiter on, up to the end of the line.
/// @param tabs What the operator in front of it says about tabs.
/// @return The delimiter and the number of bytes that it takes; nothing if it is none.
[[nodiscard]] std::optional<std::pair<HereDelimiter, std::size_t>> readHereDelimiter(std::string_view rest,
                                                                                     TabHandling tabs);

/// The delimiters of the here-documents that a line starts, to pass over their lines before the line is
/// read.
/// @param line A line of a typed input.
/// @return Them, in order.
[[nodiscard]] std::vector<HereDelimiter> hereDelimitersIn(std::string_view line);

} // namespace endo::frontend::syntax
