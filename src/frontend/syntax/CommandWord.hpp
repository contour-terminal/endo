// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Command.hpp>

/// Bare words of commands: what is special in them, and what a shell would read differently.
namespace endo::frontend::syntax
{

/// Where a bare word stands in an argument, which can consist of several words and strings.
enum class WordPosition : uint8_t
{
    Start,        ///< At its start.
    BehindString, ///< Directly behind a string. There a `~` is text.
};

/// What is wrong with a bare word.
struct WordMistake
{
    std::string_view message; ///< What is wrong.
    std::string_view hint;    ///< What to write instead.
};

/// @param text A text.
/// @return Whether it can be the name of an environment variable.
[[nodiscard]] bool isVariableName(std::string_view text) noexcept;

/// @param source The source from a `$(` or a backtick on.
/// @param ends The characters behind which the command cannot go on.
/// @return What files write instead of the command in it, such as `(& date)?`.
[[nodiscard]] std::string commandInsteadOf(std::string_view source, std::string_view ends);

/// Looks for something in a bare word that a shell would read differently.
/// @param text The word.
/// @param position Where it stands.
/// @return The first mistake, or nothing.
[[nodiscard]] std::optional<WordMistake> findWordMistake(std::string_view text, WordPosition position);

/// Divides a bare word into its parts.
/// @param text The word.
/// @param range Where it stands in the source.
/// @param position Where it stands in the argument.
/// @return The parts; together they are the whole word.
[[nodiscard]] std::vector<WordPart> splitWord(std::string_view text,
                                              SourceRange range,
                                              WordPosition position);

} // namespace endo::frontend::syntax
