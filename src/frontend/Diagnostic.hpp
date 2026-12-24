// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <typedtree/Tree.hpp>

/// The front end of the strict language.
namespace endo::frontend
{

/// Lines and columns start at 1, columns count Unicode characters, the end column is one past the
/// last character.
using typedtree::SourceRange;

/// How much a diagnostic weighs.
enum class Severity : uint8_t
{
    Error,   ///< The program is rejected.
    Warning, ///< The program is accepted, but something looks wrong.
    Note,    ///< Additional information on another diagnostic.
};

/// Whose fault an error is.
enum class DiagnosticCause : uint8_t
{
    Program,      ///< Something is wrong in the file.
    NotSupported, ///< The file is right, but the front end cannot handle it yet.
};

/// A change of a text.
struct TextEdit
{
    SourceRange range; ///< What is replaced; an empty range inserts.
    std::string text;  ///< What stands there afterwards. Its line breaks are `\n`.
    bool operator==(TextEdit const&) const = default;
};

/// One message about one place in a source file.
struct Diagnostic
{
    Severity severity {};      ///< How much it weighs.
    std::string message;       ///< What is wrong.
    std::string file;          ///< The name of the file.
    SourceRange range;         ///< The place in the file.
    std::string hint;          ///< How to fix it; empty if there is no suggestion.
    DiagnosticCause cause {};  ///< Whose fault it is.
    std::vector<TextEdit> fix; ///< What corrects it for certain; empty if nothing does.
};

/// Collects the diagnostics of one file, in the order in which they are reported.
class Diagnostics
{
  public:
    /// @param file The name of the file that the diagnostics are about.
    explicit Diagnostics(std::string file);

    /// Reports an error.
    /// @param range The place in the file.
    /// @param message What is wrong.
    /// @param hint How to fix it; empty if there is no suggestion.
    void error(SourceRange range, std::string message, std::string hint = {});

    /// Reports as an error that something is not supported yet.
    /// @param range The place in the file.
    /// @param message What is not supported.
    void notSupported(SourceRange range, std::string message);

    /// Reports a warning.
    /// @param range The place in the file.
    /// @param message What looks wrong.
    /// @param hint How to fix it; empty if there is no suggestion.
    void warning(SourceRange range, std::string message, std::string hint = {});

    /// Adds information to what was reported before.
    /// @param range The place in the file.
    /// @param message The information.
    void note(SourceRange range, std::string message);

    /// Reports something as it is, but for this file.
    void add(Diagnostic diagnostic);

    /// @return Whether an error has been reported.
    [[nodiscard]] bool hasErrors() const noexcept;

    /// @return Everything reported, in order. The view is valid until the next report.
    [[nodiscard]] std::span<Diagnostic const> all() const noexcept;

  private:
    void add(Severity severity, SourceRange range, std::string message, std::string hint);

    std::string _file;
    std::vector<Diagnostic> _diagnostics;
};

/// What printable() does with a tab.
enum class Tabs : uint8_t
{
    Keep,    ///< It stays, as in a source line.
    Replace, ///< It is replaced like a control character, as for a path or a name.
};

/// Replaces control characters, line separators, characters that change the direction of the text, and
/// bytes that are no UTF-8, by a placeholder of one column each, so that text from an untrusted source
/// cannot steer the terminal. Characters keep their number.
/// @param text The text.
/// @param tabs Whether tabs stay.
/// @return The text that can be shown.
[[nodiscard]] std::string printable(std::string_view text, Tabs tabs = Tabs::Keep);

/// The same for a text of several lines: line feeds stay too.
/// @param text The text.
/// @return It with as many characters as before.
[[nodiscard]] std::string printableLines(std::string_view text);

/// The line that a diagnostic is about, and what is marked in it.
struct Excerpt
{
    std::string line;  ///< The first line of the range, see printable().
    size_t start = 0;  ///< How many characters are in front of what is marked.
    size_t length = 1; ///< How many characters are marked; one behind the line if something is missing there.
    std::string marks; ///< Goes under the line: spaces and tabs, and a `^` for each column that is marked.
};

/// Finds the line that a diagnostic is about. A range that reaches behind the source is moved to the nearest
/// place that exists.
/// @param range The range.
/// @param source The whole text of the file.
/// @return The line; nothing if the range has line 0, so no place.
[[nodiscard]] std::optional<Excerpt> excerptOf(SourceRange const& range, std::string_view source);

/// Writes a diagnostic for a terminal: the message, the place, the source line, a line with carets
/// under the range and, if there is a hint, a `fix:` line. Every line ends with a line feed.
///
/// The carets cover the range on its first line, in terminal columns, and there is at least one. A
/// range that reaches behind the source is shown at the nearest place that exists. A range with line 0
/// has no place: only the name of the file is shown.
///
/// The texts go through printable(), so text from an untrusted file cannot steer the terminal. In the name
/// of the file, tabs are replaced too.
/// @param diagnostic The diagnostic.
/// @param source The whole text of the file the diagnostic is about.
/// @return The text.
[[nodiscard]] std::string formatDiagnostic(Diagnostic const& diagnostic, std::string_view source);

} // namespace endo::frontend
