// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file CommandWord.hpp
/// @brief An argument of a built-in command: its text, and whether the source wrote it.

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace endo::commands
{

/// Where the text of a word comes from.
enum class WordOrigin : std::uint8_t
{
    Written, ///< From the source, so it can be an option.
    Data,    ///< From a value that the program computed, so it never is one.
    Split,   ///< The same, from a list that `$(…)` or `$NAME` was divided into: it differs only in what is
             ///< said.
};

/// An argument of a built-in command.
///
/// It converts to no text: what a command takes for an option, or for another word of its own syntax, is
/// asked with the functions here, which say no to every word that is data. Where the text is meant, it is
/// #text.
struct CommandWord
{
    std::string text;
    WordOrigin origin = WordOrigin::Written;

    /// @return Whether it can be an option: written, with a `-` in front, and longer than that.
    [[nodiscard]] bool isOption() const noexcept
    {
        return origin == WordOrigin::Written && text.size() > 1 && text.starts_with('-');
    }

    /// @return Whether it is a written `--`.
    [[nodiscard]] bool isEndOfOptions() const noexcept { return is("--"); }

    /// @return Whether it is a written `-`.
    [[nodiscard]] bool isStandardInput() const noexcept { return is("-"); }

    /// @param word A word of the command's own syntax, such as `!` or `(` of `find`.
    /// @return Whether it is this one, which it can only be if it is written.
    [[nodiscard]] bool is(std::string_view word) const noexcept
    {
        return origin == WordOrigin::Written && text == word;
    }

    /// @return Whether it is data that reads like an option, or like another part of a command's syntax: a
    /// program of the system, which knows no origin, would take it for that.
    [[nodiscard]] bool readsLikeSyntax() const noexcept
    {
        return origin != WordOrigin::Written
               && ((text.size() > 1 && text.starts_with('-')) || text == "!" || text == "(" || text == ")"
                   || text == ",");
    }

    /// @return How to pass it as an option after all, for a message.
    [[nodiscard]] std::string howToPassAsOption() const
    {
        if (origin == WordOrigin::Split)
            return R"(...(split " " $(…)))";
        // Between quotes such a character would end the text, or make another one of it.
        auto const isPlain = std::ranges::none_of(text, [](char each) {
            return each == '"' || each == '\\' || (each >= 0 && each < ' ') || each == '\x7f';
        });
        return isPlain ? "...([\"" + text + "\"])" : "...([option])";
    }

    /// Whether two are the same text of the same origin.
    [[nodiscard]] bool operator==(CommandWord const&) const = default;
};

/// @param texts Words of a source.
/// @return Them as written words.
[[nodiscard]] inline std::vector<CommandWord> writtenWords(std::span<std::string const> texts)
{
    auto words = std::vector<CommandWord> {};
    words.reserve(texts.size());
    for (auto const& text: texts)
        words.push_back(CommandWord { .text = text });
    return words;
}

/// @param words Arguments of a command.
/// @return Their texts, for whoever takes every word as a text, such as a program of the system.
[[nodiscard]] inline std::vector<std::string> textsOf(std::span<CommandWord const> words)
{
    auto texts = std::vector<std::string> {};
    texts.reserve(words.size());
    std::ranges::transform(words, std::back_inserter(texts), &CommandWord::text);
    return texts;
}

} // namespace endo::commands
