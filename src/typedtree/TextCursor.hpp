// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <typedtree/Text.hpp>
#include <typedtree/TextTokens.hpp>

/// @file TextCursor.hpp
/// Goes through the tokens of the text form and says what is wrong with them. Not part of the interface of
/// the library.

namespace endo::typedtree::text
{

/// Success, or the first error.
using Status = std::expected<void, TextError>;

/// Runs steps in order until one fails.
/// @param step Functions without parameters that return a Status.
/// @return The first error, if there is one.
template <typename... Step>
[[nodiscard]] Status inOrder(Step&&... step)
{
    auto status = Status {};
    static_cast<void>(((status = std::invoke(std::forward<Step>(step))).has_value() && ...));
    return status;
}

/// A place in the text.
struct Position
{
    uint32_t line = 1;   ///< The line, counted from 1.
    uint32_t column = 1; ///< The column, counted from 1 in Unicode characters.
};

/// Takes a number from the start of a text.
/// @param text The text; what was read is removed.
/// @param number Gets the number.
/// @return What is wrong if there is no number or it does not fit.
[[nodiscard]] std::errc takeNumber(std::string_view& text, uint32_t& number) noexcept;

/// @return How a message shows a token.
[[nodiscard]] std::string describe(Token const& token);

/// @return A failure at a place.
[[nodiscard]] std::unexpected<TextError> fail(Position position, std::string message);

/// The place in a list of tokens that reading has reached.
class Cursor
{
  public:
    /// @param tokens All tokens of a text; the last one is End or Invalid. They must outlive the cursor.
    explicit Cursor(std::span<Token const> tokens): _tokens { tokens } {}

    /// @param distance How many tokens to look ahead.
    /// @return The token there, or the last one if there are not as many.
    [[nodiscard]] Token const& peek(std::size_t distance = 0) const;

    /// Goes on behind the next token.
    void advance();

    /// @return Where the next token starts.
    [[nodiscard]] Position here() const;

    /// @return Whether the next token is of a certain kind.
    [[nodiscard]] bool isAt(TokenKind kind) const { return peek().kind == kind; }

    /// @return Whether the next token is a certain word.
    [[nodiscard]] bool isAtWord(std::string_view word) const;

    /// @return Whether the next thing is a form with a certain name.
    [[nodiscard]] bool isAtForm(std::string_view name) const;

    /// Fails at the next token, because something else should stand there.
    /// @param expected What should stand there, for the message.
    [[nodiscard]] std::unexpected<TextError> failExpecting(std::string_view expected) const;

    /// Goes on behind a token of a certain kind.
    /// @param kind The kind that must come next.
    /// @param expected How the message calls it.
    [[nodiscard]] Status take(TokenKind kind, std::string_view expected);

    /// Goes on behind an opening parenthesis.
    [[nodiscard]] Status open() { return take(TokenKind::Open, "'('"); }

    /// Goes on behind an opening parenthesis and a certain word.
    [[nodiscard]] Status open(std::string_view name);

    /// Goes on behind a closing parenthesis.
    [[nodiscard]] Status close() { return take(TokenKind::Close, "')'"); }

    /// Reads a number without sign or leading zeros.
    /// @param number Gets the number.
    /// @param expected How the message calls it.
    [[nodiscard]] Status readNumber(uint32_t& number, std::string_view expected);

    /// Reads things until the form around them ends, and its end.
    /// @param read Reads one of them and returns a Status.
    template <typename Read>
    [[nodiscard]] Status readUntilClosed(Read const& read)
    {
        while (!isAt(TokenKind::Close))
            if (auto status = std::invoke(read); !status)
                return status;
        return close();
    }

  private:
    std::span<Token const> _tokens;
    std::size_t _next = 0; ///< The index of the next token.
};

} // namespace endo::typedtree::text
