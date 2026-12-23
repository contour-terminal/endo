// SPDX-License-Identifier: Apache-2.0
#include "TextTokens.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <optional>
#include <utility>

#include <typedtree/TextScalars.hpp>

namespace endo::typedtree::text
{

namespace
{
    constexpr auto ByteOrderMark = std::string_view { "\xEF\xBB\xBF" };

    /// @return Whether a character ends a word or number.
    bool isDelimiter(char c)
    {
        return std::string_view { " \r\n()\";" }.contains(c);
    }

    TokenKind kindOfWord(char first)
    {
        if (first == '@')
            return TokenKind::Range;
        return first == '-' || (first >= '0' && first <= '9') ? TokenKind::Number : TokenKind::Word;
    }

    class Tokenizer
    {
      public:
        explicit Tokenizer(std::string_view text): _rest { text } {}

        std::expected<std::vector<Token>, TextError> run()
        {
            auto tokens = std::vector<Token> {};
            auto depth = std::size_t { 0 };
            if (_rest.size() > TextSizeLimit)
                return std::unexpected { TextError {
                    .message = "text is larger than 16 MiB", .line = 1, .column = 1 } };
            static_assert(TextSizeLimit == std::size_t { 16 } * 1024 * 1024, "the message names the limit");
            if (_rest.starts_with(ByteOrderMark))
                return std::vector { invalid("the text starts with a byte order mark") };
            while (true)
            {
                auto const sizeBefore = _rest.size();
                auto const isSpaceValid = skipSpace();
                auto const isSeparated = _rest.size() != sizeBefore;
                auto token = isSpaceValid ? next() : invalid("invalid UTF-8");
                if (!isSeparated && !tokens.empty() && !isParenthesis(tokens.back()) && !isParenthesis(token)
                    && token.kind != TokenKind::End && token.kind != TokenKind::Invalid)
                    token = Token {
                        .kind = TokenKind::Invalid,
                        .text = "expected a space between two tokens",
                        .line = token.line,
                        .column = token.column,
                    };
                if (token.kind == TokenKind::Open && ++depth > NestingLimit)
                    return std::unexpected { TextError {
                        .message = "nested too deeply",
                        .line = token.line,
                        .column = token.column,
                    } };
                if (token.kind == TokenKind::Close && depth > 0)
                    --depth;
                tokens.push_back(std::move(token));
                if (tokens.back().kind == TokenKind::End || tokens.back().kind == TokenKind::Invalid)
                    return tokens;
            }
        }

      private:
        static bool isParenthesis(Token const& token)
        {
            return token.kind == TokenKind::Open || token.kind == TokenKind::Close;
        }

        [[nodiscard]] Token token(TokenKind kind, std::string text = {}) const
        {
            return { .kind = kind, .text = std::move(text), .line = _line, .column = _column };
        }

        /// @return A token that says what is wrong at the current place.
        [[nodiscard]] Token invalid(std::string message) const
        {
            return token(TokenKind::Invalid, std::move(message));
        }

        /// Goes on by one line feed or one character of one column.
        void advance(std::size_t bytes = 1)
        {
            if (_rest.front() == '\n')
            {
                ++_line;
                _column = 1;
            }
            else
            {
                ++_column;
            }
            _rest.remove_prefix(bytes);
        }

        /// Skips spaces, line breaks and comments. A carriage return counts only before a line feed.
        /// @return False if a comment holds invalid UTF-8; the place is then that of the first such byte.
        [[nodiscard]] bool skipSpace()
        {
            while (!_rest.empty())
            {
                if (_rest.front() == ';')
                {
                    if (!skipComment())
                        return false;
                }
                else if (_rest.front() == ' ' || _rest.front() == '\n' || _rest.starts_with("\r\n"))
                {
                    advance();
                }
                else
                {
                    break;
                }
            }
            return true;
        }

        /// Skips a comment up to its line feed. A comment takes no columns, so the end of a text is where the
        /// comment at its end starts.
        /// @return False at invalid UTF-8.
        [[nodiscard]] bool skipComment()
        {
            auto const start = _column;
            while (!_rest.empty() && _rest.front() != '\n')
            {
                auto const character = decodeUtf8(_rest);
                if (!character)
                    return false;
                advance(character->length);
            }
            _column = start;
            return true;
        }

        Token next()
        {
            if (_rest.empty())
                return token(TokenKind::End);
            switch (_rest.front())
            {
                case '(': return parenthesis(TokenKind::Open);
                case ')': return parenthesis(TokenKind::Close);
                case '"': return string();
                default: return word();
            }
        }

        Token parenthesis(TokenKind kind)
        {
            auto result = token(kind);
            advance();
            return result;
        }

        Token word()
        {
            auto result = token(kindOfWord(_rest.front()));
            while (!_rest.empty() && (!isDelimiter(_rest.front()) || _rest.front() == '\r'))
            {
                auto const character = decodeUtf8(_rest);
                if (!character)
                    return invalid("invalid UTF-8");
                if (character->character <= U' ' || character->character > U'~')
                {
                    if (_rest.starts_with("\r\n"))
                        break;
                    return invalid(std::format("unexpected character U+{:04X}",
                                               static_cast<uint32_t>(character->character)));
                }
                result.text += _rest.front();
                advance();
            }
            return result;
        }

        Token string()
        {
            auto result = token(TokenKind::String);
            advance();
            while (true)
            {
                if (_rest.empty() || _rest.front() == '\n' || _rest.starts_with("\r\n"))
                    return Token {
                        .kind = TokenKind::Invalid,
                        .text = "unterminated string",
                        .line = result.line,
                        .column = result.column,
                    };
                if (_rest.front() == '"')
                {
                    advance();
                    return result;
                }
                if (_rest.front() == '\\')
                {
                    auto const escaped = escape();
                    if (!escaped)
                        return invalid(escaped.error());
                    result.text += *escaped;
                    continue;
                }
                auto const character = decodeUtf8(_rest);
                if (!character)
                    return invalid("invalid UTF-8");
                if (isControl(character->character))
                    return invalid(std::format("a control character must be written as \\u{{{:x}}}",
                                               static_cast<uint32_t>(character->character)));
                result.text += _rest.substr(0, character->length);
                advance(character->length);
            }
        }

        /// Reads an escape and goes on behind it if it is valid.
        /// @return The bytes it stands for, or what is wrong.
        std::expected<std::string, std::string> escape()
        {
            struct Escape
            {
                char letter;
                char value;
            };

            constexpr auto Escapes = std::to_array<Escape>({
                { .letter = 'n', .value = '\n' },
                { .letter = 't', .value = '\t' },
                { .letter = 'r', .value = '\r' },
                { .letter = '"', .value = '"' },
                { .letter = '\\', .value = '\\' },
            });
            auto const letter = _rest.size() > 1 ? _rest[1] : '\0';
            for (auto const& known: Escapes)
                if (known.letter == letter)
                {
                    advance();
                    advance();
                    return std::string { known.value };
                }
            if (letter != 'u')
                return std::unexpected { "unknown escape in a string" };
            return unicodeEscape();
        }

        std::expected<std::string, std::string> unicodeEscape()
        {
            constexpr auto MostDigits = std::size_t { 6 };
            auto const malformed = std::unexpected { std::string {
                "\\u must be followed by one to six hexadecimal digits in braces" } };
            auto const end = _rest.find('}');
            if (!_rest.starts_with("\\u{") || end == std::string_view::npos)
                return malformed;
            auto const digits = _rest.substr(3, end - 3);
            auto value = uint32_t { 0 };
            auto const* const first = digits.data();
            auto const* const last = first + digits.size();
            auto const [stop, error] = std::from_chars(first, last, value, 16);
            if (digits.empty() || digits.size() > MostDigits || error != std::errc {} || stop != last)
                return malformed;
            if (value > 0x10'FFFF || (value >= 0xD800 && value <= 0xDFFF))
                return std::unexpected { std::format("\\u{{{}}} is not a Unicode character", digits) };
            _column += static_cast<uint32_t>(end + 1);
            _rest.remove_prefix(end + 1);
            return encodeUtf8(value);
        }

        std::string_view _rest; ///< What was not read yet.
        uint32_t _line = 1;
        uint32_t _column = 1;
    };
} // namespace

std::expected<std::vector<Token>, TextError> tokenize(std::string_view text)
{
    return Tokenizer { text }.run();
}

} // namespace endo::typedtree::text
