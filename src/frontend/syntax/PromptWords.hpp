// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <endo-language/lexer/Lexer.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Syntax.hpp>

/// What is special in the texts of a command at the prompt: rules D3 of docs/internals/prompt.md.
namespace endo::frontend::syntax
{

class Parser;

/// Where a text stands in which something is expanded.
enum class ExpansionPlace : uint8_t
{
    DoubleQuotes, ///< In a `"…"` of a command.
    HereDocument, ///< Between `<<EOF` and `EOF`.
    Expression,   ///< In a `"…"` of an expression, which has the escapes of files.
};

/// The tokens at the prompt that stand for the value of a variable, the last exit code or an output.
inline constexpr auto ExpansionStarts =
    std::array { Token::DollarName, Token::DollarBraceName, Token::DollarQuestion, Token::DollarRndOpen };

/// An escape in a string.
struct EscapeText
{
    std::string text;   ///< What it stands for.
    std::size_t length; ///< How many bytes it takes.
};

/// One thing that is special in a text.
struct ExpansionRule
{
    std::string_view start; ///< What it starts with.
    /// Reads it, and adds what stands for it. It gets the text from there on and the place of its first
    /// character. Returns the number of bytes that it takes; 0 if it is plain text after all.
    std::size_t (Parser::*read)(std::string_view rest,
                                ExpansionPlace place,
                                SourceRange range,
                                std::vector<ExprPtr>& parts);
};

/// @param text A text.
/// @param start Where it starts.
/// @return The place behind it, as the start of a range; its end is that of `start`.
[[nodiscard]] SourceRange placeBehind(std::string_view text, SourceRange start) noexcept;

} // namespace endo::frontend::syntax
