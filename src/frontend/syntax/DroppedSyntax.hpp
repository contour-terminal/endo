// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

/// Syntax of other shells that Endo does not have: the first table of rule D5 of docs/internals/prompt.md.
namespace endo::frontend::syntax
{

/// Where a way of writing something is reported with the message for the prompt.
enum class DroppedIn : uint8_t
{
    Prompt,     ///< In a file it is no mistake, or has another message.
    Everywhere, ///< Also in a file.
};

/// A way of writing something that was dropped.
struct DroppedSyntax
{
    std::string_view start;   ///< What a part starts with; empty if it can stand anywhere in one.
    std::string_view message; ///< What is wrong; `{}` stands for what droppedSubject() gives.
    std::string_view hint;    ///< What to write instead; `{}` likewise.
    DroppedIn where {};       ///< Where it is reported.
};

/// What a file says of a here-document.
inline constexpr auto NoHereDocument =
    std::string_view { "'<<' is not available: there are no here-documents in files" };
inline constexpr auto InputHint =
    std::string_view { "read the input from a file with '<', or from a command" };

/// Looks for dropped syntax in a part of a line, as far as its start tells.
/// @param text The line from the start of the part on, without blanks in front.
/// @return The entry that fits, or null.
[[nodiscard]] DroppedSyntax const* findDropped(std::string_view text) noexcept;

/// @param dropped An entry that findDropped() gave for this text.
/// @param text The same text.
/// @return What stands in place of each `{}` in the message and the hint of the entry, such as the name of a
///         function; empty if the entry has none.
[[nodiscard]] std::string droppedSubject(DroppedSyntax const& dropped, std::string_view text);

/// @param source The source from a backtick on, up to the end of the line.
/// @return How to write the command between the backticks at the prompt.
[[nodiscard]] std::string backtickHint(std::string_view source);

} // namespace endo::frontend::syntax
