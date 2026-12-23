// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <ide/CompletionSpot.hpp>

/// Words of commands at the prompt: what they stand for, and how to write a name so that it stands for
/// itself. The parser of the prompt says what a word is, so there is no list of special characters here.
namespace endo::ide
{

/// What the `~` at the start of a word is.
enum class Tilde : uint8_t
{
    Character, ///< An ordinary character, or there is none.
    Home,      ///< A home directory.
};

/// What a word stands for.
struct WordText
{
    std::string text; ///< Without quotes; a home directory is still written with its `~`.
    Tilde tilde {};   ///< What a `~` at its start is.
    bool operator==(WordText const&) const = default;
};

/// @param written A word as it is written.
/// @return What it stands for; nothing if it is no word, more than one, or stands for something that is known
///         only when it runs, such as the files that fit a `*`.
[[nodiscard]] std::optional<WordText> readWord(std::string_view written);

/// A word that writeWord() has written.
struct WrittenWord
{
    std::string text;     ///< The word.
    WordQuotes quotes {}; ///< Those that its last character closes.
};

/// Writes a word, with quotes if it needs them.
/// @param word What it has to stand for.
/// @param quotes Those that the user has chosen. If the word cannot be written in them, it gets others.
/// @return A word for which readWord() gives the same; nothing if there is none.
[[nodiscard]] std::optional<WrittenWord> writeWord(WordText const& word, WordQuotes quotes);

} // namespace endo::ide
