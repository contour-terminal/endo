// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/WordScope.hpp>

/// Here-documents and here-strings, which only the prompt has: rules D3 of docs/internals/prompt.md.

namespace endo::frontend::syntax
{

/// Whether the prompt has here-documents.
enum class HereDocumentSupport : uint8_t
{
    Offered,
    Refused, ///< Each is an error, and its lines are text all the same: they never run.
};

/// The one place that decides it. `<<<` is not touched by it.
inline constexpr auto HereDocuments = HereDocumentSupport::Offered;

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
/// @return The delimiter and the number of bytes that it takes; nothing if the language has no such one:
///         only a whole word can have quotes, and `\`, `$` and backticks need them.
[[nodiscard]] std::optional<std::pair<HereDelimiter, std::size_t>> readHereDelimiter(std::string_view rest,
                                                                                     TabHandling tabs);

/// What stands at a `<<` or `<<-`.
struct HereOperator
{
    std::size_t length = 0; ///< The bytes of the operator and its word.
    /// Whether blanks stand between the two. Then it starts a here-document only where a command can have
    /// one; otherwise it composes two functions.
    bool isSpaced = false;
    /// The word as other shells read it, also where readHereDelimiter() refuses it, since the lines behind
    /// such a mistake are text all the same. A number counts if it touches the operator. Nothing if no word
    /// follows, or a number behind a blank, as in `1 << 2`.
    std::optional<HereDelimiter> delimiter;
};

/// The one rule for where a here-document starts, at the prompt: `<<` or `<<-` right in front of a word or
/// quote, in every place outside of strings and comments, also where none is allowed.
/// @param text The source from the operator on, which is not `<<<`.
[[nodiscard]] HereOperator readHereOperator(std::string_view text);

/// @param source Any source.
/// @return The word behind each `<<` and `<<-` in it, also behind those that start no here-document. Each end
/// word of a
///         here-document is one of these.
[[nodiscard]] std::set<std::string, std::less<>> hereWordsIn(std::string_view source);

/// In a line that is refused, nobody knows what was meant. So a `<<` with blanks behind it starts a text,
/// too, unless the word behind it is a name, so that it composes two functions.
/// @param operation A `<<` with blanks in front of its word.
/// @param scope The names in scope.
[[nodiscard]] bool takesTextWhenRefused(HereOperator const& operation, WordScope const& scope);

/// @param before The character in front of a `#` in a line that is refused.
/// @return Whether the `#` starts a comment: there only at the start or behind a blank, since `repo#12` is a
///         word of a command also where the `&` in front of it was forgotten.
[[nodiscard]] bool startsRefusedComment(char before) noexcept;

/// Whether, by the raw text alone, the text of a here-document of a refused line has not ended. It starts in
/// the next line of the source, whatever is open there, and ends at the first line that is its word. A `<<`
/// in a comment counts, too, unless it is certain that it is one.
/// @param source The refused lines.
/// @param scope The names in scope.
[[nodiscard]] bool isHereTextOpen(std::string_view source, WordScope const& scope);

/// What must not follow a `<<WORD` on its line.
struct HereMistake
{
    std::string_view what; ///< The end of a message.
    std::string_view hint; ///< What to do about it.
};

/// Behind `<<WORD`, its line may only hold more of the command line, since its text starts in the next line:
/// words, strings and `$(…)` that close there, redirects, `|`, `&&`, `||`, `;`, `&` and further `<<WORD`.
/// @param rest The line behind the word.
/// @param scope The names in scope.
/// @return What else stands there; nothing if the line is right.
[[nodiscard]] std::optional<HereMistake> whatCannotFollowHereWord(std::string_view rest,
                                                                  WordScope const& scope);

/// Where the lines of here-documents end. All readers of a source ask here, so that they agree.
/// @param below The source behind the line that starts them.
/// @param delimiters Theirs, in order.
/// @return How many bytes their lines take, with the line break behind the last end word if there is one;
///         nothing if an end word does not come.
[[nodiscard]] std::optional<std::size_t> hereTextsLength(std::string_view below,
                                                         std::span<HereDelimiter const> delimiters);

/// The lines of a here-document, with that of its end word; both counted from 1.
struct HereLines
{
    SourceRange word; ///< Where the end word stands behind the operator.
    uint32_t first = 0;
    uint32_t last = 0;
};

/// A line of a source.
struct SourceLine
{
    uint32_t number = 1;   ///< Counted from 1.
    std::string_view text; ///< What stands in it.
};

/// @param source A typed input.
/// @return Its last line that is no line of a here-document.
[[nodiscard]] SourceLine lastLineOfCode(std::string_view source);

/// The delimiters of the here-documents that a line starts, to pass over their lines before the line is
/// read.
/// @param line A line of a typed input.
/// @return Them, in order.
[[nodiscard]] std::vector<HereDelimiter> hereDelimitersIn(std::string_view line);

} // namespace endo::frontend::syntax
