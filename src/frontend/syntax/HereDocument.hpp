// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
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

/// What stands for a line of a here-document that belongs to a command in front of the part that is read, see
/// sourceFrom(). It is a comment, so it is passed over where no here-document takes it, and hardly a line of
/// a source is it.
inline constexpr auto TakenLine = std::string_view { "#<<taken>>" };

/// Replaces the lines of here-documents whose operators stand in front of a place by TakenLine, where these
/// lines stand behind the line of the place.
/// @param source The source.
/// @param read The same with everything in front of the place replaced by blanks, which is what is changed.
/// @param line The line of the place, counted from 1.
/// @param offset Where the place is, in bytes.
/// @return The source with as many lines as before.
[[nodiscard]] std::string withoutHereTexts(std::string_view source,
                                           std::string_view read,
                                           uint32_t line,
                                           std::size_t offset);

/// A line of a source.
struct SourceLine
{
    uint32_t number = 1;   ///< Counted from 1.
    std::string_view text; ///< What stands in it.
};

/// @param source A typed input.
/// @return Its last line that is no line of a here-document.
[[nodiscard]] SourceLine lastLineOfCode(std::string_view source);

/// @param below The source behind the line that starts the here-documents.
/// @param delimiters Theirs, in order; not empty.
/// @return How many bytes their lines take, up to and including the line break behind the last end word;
///         nothing if nothing follows that word.
[[nodiscard]] std::optional<std::size_t> hereTextsLength(std::string_view below,
                                                         std::span<HereDelimiter const> delimiters);

/// The delimiters of the here-documents that a line starts, to pass over their lines before the line is
/// read.
/// @param line A line of a typed input.
/// @return Them, in order.
[[nodiscard]] std::vector<HereDelimiter> hereDelimitersIn(std::string_view line);

} // namespace endo::frontend::syntax
