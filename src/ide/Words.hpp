// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace endo::ide
{

/// What a word or sign of the language is.
enum class WordKind : uint8_t
{
    Keyword,  ///< A word that completion offers in expressions and statements.
    Operator, ///< A sign, or a word that is not offered.
};

/// A word or sign of the language with what it does.
struct WordInfo
{
    std::string_view text;    ///< How it is written.
    WordKind kind {};         ///< What it is.
    std::string_view meaning; ///< One or two sentences in Markdown.
};

/// @return All of them.
[[nodiscard]] std::span<WordInfo const> words() noexcept;

/// @param text A word or sign.
/// @return What it does; null if it has no meaning of its own.
[[nodiscard]] WordInfo const* findWord(std::string_view text) noexcept;

} // namespace endo::ide
