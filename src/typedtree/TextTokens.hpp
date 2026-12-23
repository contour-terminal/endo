// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include <typedtree/Text.hpp>

/// @file TextTokens.hpp
/// Splits the text form into tokens. Not part of the interface of the library.

namespace endo::typedtree::text
{

/// How deep parentheses may be nested.
constexpr auto NestingLimit = std::size_t { 1'000 };

/// The largest text that is read, in bytes. All tokens are kept, so the memory needed grows with the text.
constexpr auto TextSizeLimit = std::size_t { 16 } * 1024 * 1024;

/// What a token is.
enum class TokenKind : uint8_t
{
    Open,    ///< `(`
    Close,   ///< `)`
    Word,    ///< Such as `callDirect`.
    Number,  ///< Starts with a digit or `-`.
    String,  ///< A string in quotes.
    Range,   ///< Starts with `@`.
    End,     ///< The end of the text.
    Invalid, ///< Something that is no token; nothing comes after it.
};

/// The smallest part of the text form.
struct Token
{
    TokenKind kind {};  ///< What it is.
    std::string text;   ///< As written; for String the value, and for Invalid what is wrong.
    uint32_t line {};   ///< The line it starts in, counted from 1.
    uint32_t column {}; ///< The column it starts at, counted from 1 in Unicode characters.
};

/// Splits a text into tokens.
/// @param text The text, in UTF-8.
/// @return The tokens, of which the last and no other is End or Invalid; or an error if parentheses are
///         nested deeper than NestingLimit.
[[nodiscard]] std::expected<std::vector<Token>, TextError> tokenize(std::string_view text);

} // namespace endo::typedtree::text
