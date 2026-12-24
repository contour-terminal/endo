// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Dialect.hpp>
#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <frontend/syntax/WordScope.hpp>

/// A line of the prompt as a list of parts: rules D1 and D9 of docs/internals/prompt.md.
namespace endo::frontend::syntax
{

/// When a part runs, given how the parts in front of it ended.
enum class Joiner : uint8_t
{
    Always,      ///< It is the first one, or behind a `;` or a line break.
    IfSucceeded, ///< Behind `&&`.
    IfFailed,    ///< Behind `||`.
};

/// What a part is.
enum class PartRole : uint8_t
{
    Statement, ///< A definition, an assignment or a loop.
    Value,     ///< A bare expression or command.
    Truth,     ///< `true` or `false` alone, which are commands.
};

/// Whether `&&` or `||` follows, so that the success of a part decides.
enum class Deciding : uint8_t
{
    No,
    Yes,
};

/// Whether a part can change the names that later parts see.
enum class NameChange : uint8_t
{
    None,
    Possible, ///< `cd`, `source`, `.` or `dirconfig`.
};

/// A part of a line.
struct LinePart
{
    Joiner joiner {};         ///< When it runs.
    PartRole role {};         ///< What it is.
    Deciding deciding {};     ///< Whether its success decides about the next part.
    NameChange nameChange {}; ///< Whether it can change the names in scope.
    /// For a construct such as `let` or `if`: the lines below belong to it if they start behind this column.
    /// Nothing if no line belongs to it only because it is indented.
    std::optional<uint32_t> blockColumn;
    SourceRange range; ///< Where it stands, without what separates it from others.
    File file;         ///< Its tree, with one statement. The nodes have the places of the whole line.
};

/// A token of a line, for showing the line.
struct LineToken
{
    Token kind {};               ///< What it is; Token::String for a whole string.
    Word word {};                ///< The meaning of the word, if it has one.
    SourceRange range;           ///< Where it stands.
    bool isBareWord = false;     ///< Whether it is a word of a command.
    bool startsPart = false;     ///< Whether a part starts with it.
    bool hasSpaceBefore = false; ///< Whether it does not touch the token before it.
    bool isHereText = false;     ///< Whether it is the text of a here-document, below the line of its `<<`.
};

/// What parseLine() returns.
struct ParsedLine
{
    std::vector<LinePart>
        parts;                 ///< The parts, in order. After an error, the last one is that with the error.
    bool isIncomplete = false; ///< Whether more text is needed. The diagnostics then say why.
    /// All tokens, also those behind an error. A string stands in front of what is in its holes.
    std::vector<LineToken> tokens;
    /// The lines that here-documents took as text.
    std::vector<HereLines> hereLines;
};

/// @param command The name of a command.
/// @return Whether it can change which names are in scope.
[[nodiscard]] bool changesNames(std::string_view command) noexcept;

/// Divides a line into its parts and reads each. Stops at the first error.
///
/// All parts are read with the same names, those from before the line. In `let f a = a; f 3`, the second part
/// is thus read as a command, and there can even be an error in it that is none. To read a line for good, go
/// part by part: read it, take the first part, add the names that it defines to the scope, and read the
/// result of sourceFrom() for the place of the second part, with the joiner of that. Only an error in the
/// first part counts.
/// @param source The text, which can have several lines.
/// @param scope The names in scope.
/// @param diagnostics Receives the error.
/// @param joiner The joiner of the first part. Behind `&&` and `||`, further ones divide values, too, so that
/// `make && test () || undo ()` is read from left to right.
/// @return The parts.
[[nodiscard]] ParsedLine parseLine(std::string source,
                                   WordScope const& scope,
                                   Diagnostics& diagnostics,
                                   Joiner joiner = Joiner::Always);

/// Where a part starts that has not been read.
struct PartStart
{
    SourceRange place;              ///< The place of its first token.
    Joiner joiner = Joiner::Always; ///< When it runs.
};

/// What parseFirstPart() returns.
struct FirstPart
{
    /// What parseLine() returns for a line that ends in front of `next`: one part, or none if there is
    /// nothing.
    ParsedLine line;
    std::optional<PartStart> next; ///< What follows. Nothing at the end of the text and after an error.
};

/// Reads the first part of a line, and nothing of the next one but where it starts. So a text of many parts
/// is not read again for each of them. See parseLine() for the parameters.
/// @param freeLine The lines up to this one are texts of here-documents of parts in front, if they stand
///                 behind the line of the operator.
/// @return The same part as the first one of parseLine().
[[nodiscard]] FirstPart parseFirstPart(std::string source,
                                       WordScope const& scope,
                                       Diagnostics& diagnostics,
                                       Joiner joiner = Joiner::Always,
                                       uint32_t freeLine = 0);

/// @param source The text of a line.
/// @param place Where a part of it stands.
/// @return The source with blanks for what stands in front of a place on its line, and with empty lines
/// above.
///         So the places in the rest stay the same.
/// @param taken The lines of here-documents. Those whose operator stands in front of the place are empty in
///              the result, since their text is read already; nobody has to look for a `<<` again.
[[nodiscard]] std::string sourceFrom(std::string_view source,
                                     SourceRange const& place,
                                     std::span<HereLines const> taken = {});

/// @param source The text of a line.
/// @param place Where a part of it stands.
/// @return The source from that place on.
[[nodiscard]] std::string_view textFrom(std::string_view source, SourceRange const& place);

} // namespace endo::frontend::syntax
