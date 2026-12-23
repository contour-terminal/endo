// SPDX-License-Identifier: Apache-2.0
#include "TextCursor.hpp"

#include <algorithm>
#include <charconv>
#include <format>

namespace endo::typedtree::text
{

std::errc takeNumber(std::string_view& text, uint32_t& number) noexcept
{
    auto const [stop, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    text.remove_prefix(static_cast<std::size_t>(stop - text.data()));
    return error;
}

std::string describe(Token const& token)
{
    constexpr auto LongestShown = std::size_t { 40 };
    switch (token.kind)
    {
        case TokenKind::Open: return "'('";
        case TokenKind::Close: return "')'";
        case TokenKind::String: return "a string";
        case TokenKind::End: return "the end of the text";
        case TokenKind::Word:
        case TokenKind::Number:
        case TokenKind::Range:
        case TokenKind::Invalid: break;
    }
    return std::format("'{}{}'",
                       std::string_view { token.text }.substr(0, LongestShown),
                       token.text.size() > LongestShown ? "..." : "");
}

std::unexpected<TextError> fail(Position position, std::string message)
{
    return std::unexpected { TextError {
        .message = std::move(message),
        .line = position.line,
        .column = position.column,
    } };
}

Token const& Cursor::peek(std::size_t distance) const
{
    return _tokens[std::min(_next + distance, _tokens.size() - 1)];
}

void Cursor::advance()
{
    _next = std::min(_next + 1, _tokens.size() - 1);
}

Position Cursor::here() const
{
    return { .line = peek().line, .column = peek().column };
}

bool Cursor::isAtWord(std::string_view word) const
{
    return isAt(TokenKind::Word) && peek().text == word;
}

bool Cursor::isAtForm(std::string_view name) const
{
    return isAt(TokenKind::Open) && peek(1).kind == TokenKind::Word && peek(1).text == name;
}

std::unexpected<TextError> Cursor::failExpecting(std::string_view expected) const
{
    // Whether a parenthesis is right depends on the word behind it. If the text ends there, that is the
    // error.
    auto const isCutOff =
        isAt(TokenKind::Open) && (peek(1).kind == TokenKind::End || peek(1).kind == TokenKind::Invalid);
    auto const& token = peek(isCutOff ? 1 : 0);
    auto const position = Position { .line = token.line, .column = token.column };
    if (token.kind == TokenKind::Invalid)
        return fail(position, token.text);
    return fail(position, std::format("expected {}, found {}", expected, describe(token)));
}

Status Cursor::take(TokenKind kind, std::string_view expected)
{
    if (!isAt(kind))
        return failExpecting(expected);
    advance();
    return {};
}

Status Cursor::open(std::string_view name)
{
    if (!isAt(TokenKind::Open))
        return failExpecting(std::format("'({}'", name));
    advance();
    // If only the word is wrong, the error is there.
    if (!isAtWord(name))
        return failExpecting(std::format("'{}'", name));
    advance();
    return {};
}

Status Cursor::readNumber(uint32_t& number, std::string_view expected)
{
    auto rest = std::string_view { peek().text };
    auto const hasLeadingZero = rest.size() > 1 && rest.front() == '0';
    if (!isAt(TokenKind::Number) || hasLeadingZero)
        return failExpecting(expected);
    auto const error = takeNumber(rest, number);
    if (!rest.empty() || error == std::errc::invalid_argument)
        return failExpecting(expected);
    if (error != std::errc {})
        return fail(here(), std::format("{} is out of range", describe(peek())));
    advance();
    return {};
}

} // namespace endo::typedtree::text
