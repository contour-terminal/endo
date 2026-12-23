// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <ranges>
#include <span>
#include <utility>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::frontend::syntax
{

namespace
{
    constexpr auto Words = std::array {
        WordInfo { .text = "and", .word = Word::And, .role = WordRole::Continuation },
        WordInfo { .text = "as", .word = Word::As, .role = WordRole::Continuation },
        WordInfo { .text = "assert", .word = Word::Assert, .role = WordRole::Contextual },
        WordInfo { .text = "assume", .word = Word::Assume, .role = WordRole::Contextual },
        WordInfo { .text = "because", .word = Word::Because, .role = WordRole::Contextual },
        WordInfo { .text = "break", .word = Word::Break, .role = WordRole::Keyword },
        WordInfo { .text = "continue", .word = Word::Continue, .role = WordRole::Keyword },
        WordInfo { .text = "decreases", .word = Word::Decreases, .role = WordRole::Contextual },
        WordInfo { .text = "do", .word = Word::Do, .role = WordRole::Continuation },
        WordInfo { .text = "elif", .word = Word::Elif, .role = WordRole::Continuation },
        WordInfo { .text = "else", .word = Word::Else, .role = WordRole::Continuation },
        WordInfo { .text = "ensures", .word = Word::Ensures, .role = WordRole::Contextual },
        WordInfo { .text = "export", .word = Word::Export, .role = WordRole::Contextual },
        WordInfo { .text = "false", .word = Word::False, .role = WordRole::Keyword },
        WordInfo { .text = "finally", .word = Word::Finally, .role = WordRole::Continuation },
        WordInfo { .text = "for", .word = Word::For, .role = WordRole::Keyword },
        WordInfo { .text = "fun", .word = Word::Fun, .role = WordRole::Keyword },
        WordInfo { .text = "get", .word = Word::Get, .role = WordRole::Contextual },
        WordInfo { .text = "global", .word = Word::Global, .role = WordRole::Contextual },
        WordInfo { .text = "if", .word = Word::If, .role = WordRole::Keyword },
        WordInfo { .text = "import", .word = Word::Import, .role = WordRole::Contextual },
        WordInfo { .text = "in", .word = Word::In, .role = WordRole::Continuation },
        WordInfo { .text = "invariant", .word = Word::Invariant, .role = WordRole::Contextual },
        WordInfo { .text = "lazy", .word = Word::Lazy, .role = WordRole::Keyword },
        WordInfo { .text = "let", .word = Word::Let, .role = WordRole::Keyword },
        WordInfo { .text = "manual", .word = Word::Manual, .role = WordRole::Keyword },
        WordInfo { .text = "match", .word = Word::Match, .role = WordRole::Keyword },
        WordInfo { .text = "module", .word = Word::Module, .role = WordRole::Contextual },
        WordInfo { .text = "mut", .word = Word::Mut, .role = WordRole::Keyword },
        WordInfo { .text = "mutable", .word = Word::Mutable, .role = WordRole::Contextual },
        WordInfo { .text = "of", .word = Word::Of, .role = WordRole::Continuation },
        WordInfo { .text = "open", .word = Word::Open, .role = WordRole::Contextual },
        WordInfo { .text = "passthrough", .word = Word::Passthrough, .role = WordRole::Keyword },
        WordInfo { .text = "private", .word = Word::Private, .role = WordRole::Contextual },
        WordInfo { .text = "rec", .word = Word::Rec, .role = WordRole::Keyword },
        WordInfo { .text = "requires", .word = Word::Requires, .role = WordRole::Contextual },
        WordInfo { .text = "return", .word = Word::Return, .role = WordRole::Keyword },
        WordInfo { .text = "seq", .word = Word::Seq, .role = WordRole::Keyword },
        WordInfo { .text = "set", .word = Word::Set, .role = WordRole::Contextual },
        WordInfo { .text = "then", .word = Word::Then, .role = WordRole::Continuation },
        WordInfo { .text = "true", .word = Word::True, .role = WordRole::Keyword },
        WordInfo { .text = "try", .word = Word::Try, .role = WordRole::Keyword },
        WordInfo { .text = "type", .word = Word::Type, .role = WordRole::Keyword },
        WordInfo { .text = "unreachable", .word = Word::Unreachable, .role = WordRole::Contextual },
        WordInfo { .text = "use", .word = Word::Use, .role = WordRole::Keyword },
        WordInfo { .text = "uses", .word = Word::Uses, .role = WordRole::Contextual },
        WordInfo { .text = "when", .word = Word::When, .role = WordRole::Continuation },
        WordInfo { .text = "where", .word = Word::Where, .role = WordRole::Contextual },
        WordInfo { .text = "while", .word = Word::While, .role = WordRole::Keyword },
        WordInfo { .text = "with", .word = Word::With, .role = WordRole::Continuation },
        WordInfo { .text = "yield", .word = Word::Yield, .role = WordRole::Keyword },
    };
    static_assert(std::ranges::is_sorted(Words, {}, &WordInfo::text));

    /// Where a tab leads to when indentation is compared.
    constexpr auto TabWidth = uint32_t { 4 };

    /// How much of a token a message shows, in bytes.
    constexpr auto MaxShownText = std::size_t { 40 };

    constexpr auto EndOfText = static_cast<char32_t>(-1);

    /// The characters that indentation consists of.
    constexpr auto Blanks = std::string_view { " \t" };

    /// @param line The text of a line.
    /// @return How far its first other character is indented.
    [[nodiscard]] uint32_t widthOfIndentation(std::string_view line) noexcept
    {
        auto width = uint32_t { 0 };
        for (auto const character: line.substr(0, line.find_first_not_of(Blanks)))
            width = character == '\t' ? ((width / TabWidth) + 1) * TabWidth : width + 1;
        return width;
    }

    /// Reads a text from a given line on, without copying it.
    class TextSource final: public Source
    {
      public:
        /// @param text The text; it must outlive the source.
        /// @param offset Where to start; the start of a line.
        /// @param line The number of that line, counted from 0.
        TextSource(std::string_view text, std::size_t offset, std::size_t line):
            _text { text }, _start { offset }, _startLine { static_cast<int>(line) }
        {
            rewind();
        }

        void rewind() override
        {
            _offset = _start;
            _location.line = _startLine;
            _location.column = 0;
        }

        [[nodiscard]] char32_t readChar() override
        {
            // The end counts as one more column, once: the lexer takes the end of the last token from it.
            if (_offset >= _text.size())
            {
                if (_offset == _text.size())
                {
                    ++_location.column;
                    ++_offset;
                }
                return EndOfText;
            }
            auto const [character, length] = firstCharacterOf(_text.substr(_offset));
            _offset += length;
            ++_location.column;
            if (character == U'\n')
            {
                ++_location.line;
                _location.column = 0;
            }
            return character;
        }

        [[nodiscard]] char32_t peekChar() const override
        {
            return _offset < _text.size() ? firstCharacterOf(_text.substr(_offset)).value : EndOfText;
        }

        [[nodiscard]] std::string_view readGraphemeCluster() override
        {
            if (_offset >= _text.size())
                return {};
            return _text.substr(_offset, firstCharacterOf(_text.substr(_offset)).length);
        }

        [[nodiscard]] SourceLocation currentSourceLocation() const noexcept override { return _location; }

      private:
        std::string_view _text;
        std::size_t _start;
        int _startLine;
        std::size_t _offset = 0;
        SourceLocation _location;
    };

    /// @return Whether all characters of a text can be part of a name.
    [[nodiscard]] bool isNameText(std::string_view text) noexcept
    {
        while (!text.empty())
        {
            auto const [character, length] = firstCharacterOf(text);
            if (!isNameCharacter(character))
                return false;
            text.remove_prefix(length);
        }
        return true;
    }

    /// The tokens that the lexer reads as one although expressions need two.
    struct SplitToken
    {
        Token whole;  ///< What the lexer returns.
        Token first;  ///< Its first character.
        Token second; ///< Its second character.
    };

    constexpr auto SplitTokens = std::array {
        SplitToken { .whole = Token::LessRndOpen, .first = Token::Less, .second = Token::RndOpen },
        SplitToken { .whole = Token::GreaterRndOpen, .first = Token::Greater, .second = Token::RndOpen },
    };

    /// The words that the lexer has a kind of its own for.
    constexpr auto LexerWords = std::array {
        Token::Let,      Token::Mut,         Token::Fun,   Token::Match,      Token::With,
        Token::When,     Token::Type,        Token::Of,    Token::Rec,        Token::And,
        Token::As,       Token::True,        Token::False, Token::OptionSome, Token::OptionNone,
        Token::ResultOk, Token::ResultError, Token::Try,   Token::Finally,    Token::Lazy,
        Token::Seq,      Token::Yield,       Token::Use,   Token::Manual,     Token::Passthrough,
        Token::Ref,
    };

    /// The tokens besides words that a statement can start with, also a wrong one.
    constexpr auto StatementStarts = std::array {
        Token::Number,
        Token::String,
        Token::DblQuoteStart,
        Token::FStringStart,
        Token::RndOpen,
        Token::BracketOpen,
        Token::BraceOpen,
        Token::Ampersand,
        Token::Minus,
        Token::Not,
        Token::Dot,
        Token::Tilde,
        Token::Invalid,
        Token::DollarName,
        Token::DollarBraceName,
        Token::DollarBraceParam,
        Token::DollarNumber,
        Token::DollarRndOpen,
        Token::Backtick,
    };

    /// How a token is shown that Token does not name as it is written.
    struct ShownToken
    {
        Token kind;              ///< The token.
        std::string_view prefix; ///< What stands before its text.
        std::string_view suffix; ///< What stands behind its text.
    };

    constexpr auto ShownTokens = std::array {
        ShownToken { .kind = Token::DblQuoteStart, .prefix = "\"", .suffix = "" },
        ShownToken { .kind = Token::DblQuoteEnd, .prefix = "\"", .suffix = "" },
        ShownToken { .kind = Token::FStringStart, .prefix = "$\"", .suffix = "" },
        ShownToken { .kind = Token::FStringEnd, .prefix = "\"", .suffix = "" },
        ShownToken { .kind = Token::FStringExprStart, .prefix = "{", .suffix = "" },
        ShownToken { .kind = Token::FStringExprEnd, .prefix = "}", .suffix = "" },
        ShownToken { .kind = Token::String, .prefix = "'", .suffix = "'" },
        ShownToken { .kind = Token::TypeVar, .prefix = "'", .suffix = "" },
        ShownToken { .kind = Token::DollarName, .prefix = "$", .suffix = "" },
        ShownToken { .kind = Token::DollarNumber, .prefix = "$", .suffix = "" },
        ShownToken { .kind = Token::DollarBraceName, .prefix = "${", .suffix = "}" },
        ShownToken { .kind = Token::DollarBraceParam, .prefix = "${", .suffix = "}" },
    };

    /// A token that ends or starts the arguments of a type and holds one more character.
    struct AnglePair
    {
        Token kind;   ///< The token.
        Token first;  ///< What its first character is.
        Token second; ///< What its second character is.
    };

    constexpr auto AnglePairs = std::array {
        AnglePair { .kind = Token::LessRndOpen, .first = Token::Less, .second = Token::RndOpen },
        AnglePair { .kind = Token::NotEqual, .first = Token::Less, .second = Token::Greater },
        AnglePair { .kind = Token::GreaterRndOpen, .first = Token::Greater, .second = Token::RndOpen },
        AnglePair { .kind = Token::GreaterGreater, .first = Token::Greater, .second = Token::Greater },
        AnglePair { .kind = Token::GreaterEqual, .first = Token::Greater, .second = Token::Equal },
    };

    /// Splits off the first character of a token.
    /// @param token The token; keeps the first character.
    /// @return The rest, with the same kind and text.
    [[nodiscard]] SyntaxToken splitFirstCharacter(SyntaxToken& token)
    {
        auto rest = token;
        rest.range.column = token.range.column + 1;
        rest.layoutColumn = token.layoutColumn + 1;
        rest.isFirstOnLine = false;
        rest.hasSpaceBefore = false;
        rest.hasTabInIndent = false;
        token.range.endLine = token.range.line;
        token.range.endColumn = rest.range.column;
        return rest;
    }
} // namespace

WordInfo const* findWord(std::string_view text) noexcept
{
    return findRow(Words, text, &WordInfo::text);
}

bool SyntaxToken::isName() const noexcept
{
    if (kind != Token::Identifier)
        return false;
    auto const* const info = findWord(text);
    return info == nullptr || info->role == WordRole::Contextual;
}

bool SyntaxToken::startsStatement() const noexcept
{
    if (kind != Token::Identifier)
        return std::ranges::contains(StatementStarts, kind);
    auto const* const info = findWord(text);
    return info == nullptr || info->role != WordRole::Continuation;
}

TokenCursor::TokenCursor(std::string source):
    _text { normalized(std::move(source)) },
    _lines { linesOf(_text) },
    _lexer { lexerAt(0) },
    _current { read() }
{
}

SyntaxToken const& TokenCursor::ahead(std::size_t distance)
{
    while (_pending.size() < distance)
    {
        // Reading can leave a second token at the end, which belongs behind this one.
        auto const count = _pending.size();
        auto token = read();
        _pending.insert(std::next(_pending.begin(), static_cast<std::ptrdiff_t>(count)), std::move(token));
    }
    return _pending[distance - 1];
}

void TokenCursor::advance()
{
    _previousRange = _current.range;
    _previousText = shownText(_current);
    if (_pending.empty())
    {
        _current = read();
        return;
    }
    _current = std::move(_pending.front());
    _pending.pop_front();
}

void TokenCursor::splitMinus()
{
    auto number = splitFirstCharacter(_current);
    number.text.erase(0, 1);
    _current.kind = Token::Minus;
    _current.text.clear();
    _pending.push_front(std::move(number));
}

void TokenCursor::splitAngle()
{
    auto const* const pair = findRow(AnglePairs, _current.kind, &AnglePair::kind);
    // `!=` is the same token as `<>`.
    if (pair == nullptr || characterAt(_current.range) == U'!')
        return;
    auto rest = splitFirstCharacter(_current);
    _current.kind = pair->first;
    rest.kind = pair->second;
    _pending.push_front(std::move(rest));
}

void TokenCursor::rereadTick()
{
    if (!isAtLineStart() || characterAt(_current.range) != U'\'' || !_pending.empty())
        return;
    _lexer = lexerAt(std::size_t { _current.range.line } - 1);
    _comments = {};
    _isAtStart = true;
    _lastRead = {};
    --_serial;
    _current = read();
}

bool TokenCursor::isAtLineStart() const noexcept
{
    auto const indentation = textOf(_current.range.line - 1).find_first_not_of(Blanks);
    return _current.isFirstOnLine && indentation == _current.range.column - std::size_t { 1 };
}

void TokenCursor::restartBelow(uint32_t line, std::span<uint32_t const> columns)
{
    // Lines count from 1 outside and from 0 here, so `line` is the index of the line below.
    auto const startsStatement = [&](std::size_t index) {
        auto text = textOf(index);
        auto const column = widthOfIndentation(text) + 1;
        text.remove_prefix(std::min(text.find_first_not_of(Blanks), text.size()));
        return !text.empty() && !std::string_view { "#)]}" }.contains(text.front()) && !text.starts_with("//")
               && std::ranges::contains(columns, column);
    };
    auto const below = std::views::iota(std::min<std::size_t>(line, _lines.size()), _lines.size());
    auto const found = std::ranges::find_if(below, startsStatement);
    _lexer = lexerAt(found != below.end() ? *found : _lines.size());
    _comments = {};
    _isAtStart = true;
    _pending.clear();
    _lastRead = {};
    _current = read();
}

std::optional<SourceRange> TokenCursor::unclosedComment() const
{
    if (_current.kind != Token::EndOfInput || _lexer.comments().empty())
        return std::nullopt;
    auto const& comment = _lexer.comments().back();
    if (comment.style != CommentStyle::FSharp)
        return std::nullopt;

    // Only the last comment can be open, and the lexer does not tell, so count its delimiters again.
    auto rest = std::string_view { comment.text };
    auto depth = 0;
    while (rest.size() > 1)
    {
        auto const isOpening = rest.starts_with("(*");
        auto const isClosing = rest.starts_with("*)");
        depth += static_cast<int>(isOpening) - static_cast<int>(isClosing);
        rest.remove_prefix(isOpening || isClosing ? 2 : 1);
    }
    if (depth == 0)
        return std::nullopt;
    auto range = rangeOf(comment.location);
    range.endLine = range.line;
    range.endColumn = range.column + 2;
    return range;
}

std::optional<SourceRange> TokenCursor::nextDirectionChange() noexcept
{
    auto const isAtEnd = _current.kind == Token::EndOfInput;
    auto const end = isAtEnd ? _lines.size() : std::size_t { _current.range.endLine };
    while (_inspectedLines < end)
    {
        auto const column = _lines[_inspectedLines].directionChange;
        auto const line = static_cast<uint32_t>(_inspectedLines) + 1;
        if (!isAtEnd && line == end && column >= _current.range.endColumn)
            return std::nullopt;
        ++_inspectedLines;
        if (column != 0)
            return SourceRange { .line = line, .column = column, .endLine = line, .endColumn = column + 1 };
    }
    return std::nullopt;
}

char32_t TokenCursor::characterAt(SourceRange const& range) const noexcept
{
    auto line = textOf(range.line - 1);
    for ([[maybe_unused]] auto const column: std::views::iota(uint32_t { 1 }, range.column))
    {
        if (line.empty())
            break;
        line.remove_prefix(firstCharacterOf(line).length);
    }
    return line.empty() ? EndOfText : firstCharacterOf(line).value;
}

bool TokenCursor::isSpaceAt(SourceRange const& range) const noexcept
{
    auto const character = characterAt(range);
    return character == EndOfText || character == U' ' || character == U'\t';
}

std::string TokenCursor::normalized(std::string source)
{
    if (source.starts_with(ByteOrderMark))
        source.erase(0, ByteOrderMark.size());

    // Without this, a string over several lines would have other contents with CRLF than with LF.
    auto const isBreak = [](char first, char second) {
        return first == '\r' && second == '\n';
    };
    auto result = std::string {};
    result.reserve(source.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, source.size()))
        if (index + 1 == source.size() || !isBreak(source[index], source[index + 1]))
            result += source[index];
    return result;
}

std::vector<TokenCursor::Line> TokenCursor::linesOf(std::string_view text)
{
    auto lines = std::vector { Line { .offset = 0, .length = 0, .directionChange = 0 } };
    auto offset = std::size_t { 0 };
    while (offset < text.size())
    {
        auto const [character, length] = firstCharacterOf(text.substr(offset));
        offset += length;
        if (character == U'\n')
        {
            lines.push_back({ .offset = offset, .length = 0, .directionChange = 0 });
            continue;
        }
        auto& line = lines.back();
        ++line.length;
        if (line.directionChange == 0 && lookOf(character) == CharacterLook::DirectionChange)
            line.directionChange = line.length;
    }
    return lines;
}

Lexer TokenCursor::lexerAt(std::size_t line) const
{
    auto const offset = line < _lines.size() ? _lines[line].offset : _text.size();
    // The start of a line behind the last one does not exist, so stay in the last one.
    return Lexer {
        std::make_unique<TextSource>(_text, offset, std::min(line, _lines.size() - 1)),
        { .collectComments = true, .start = LexerStart::FSharp, .tickMeaning = TickMeaning::String }
    };
}

std::string_view TokenCursor::textOf(std::size_t line) const noexcept
{
    if (line >= _lines.size())
        return {};
    auto const start = _lines[line].offset;
    auto const end = line + 1 < _lines.size() ? _lines[line + 1].offset - 1 : _text.size();
    return std::string_view { _text }.substr(start, end - start);
}

SourceRange TokenCursor::rangeOf(SourceLocationRange const& location) const noexcept
{
    auto const& [begin, end, name] = location;
    auto range = SourceRange { .line = static_cast<uint32_t>(begin.line) + 1,
                               .column = static_cast<uint32_t>(begin.column) + 1,
                               .endLine = static_cast<uint32_t>(end.line) + 1,
                               .endColumn = static_cast<uint32_t>(end.column) + 1 };

    // The lexer has read the character behind the token when it takes the end. If that is a line
    // break, the end it reports is the start of the next line.
    if (end.line > begin.line && end.column == 0)
    {
        range.endLine = static_cast<uint32_t>(end.line);
        range.endColumn = _lines[static_cast<std::size_t>(end.line) - 1].length + 1;
    }
    return range;
}

SyntaxToken TokenCursor::read()
{
    do
    {
        if (!_isAtStart)
            _lexer.nextToken();
        _isAtStart = false;
    } while (_lexer.currentToken() == Token::LineFeed);

    auto token = SyntaxToken { .kind = _lexer.currentToken(),
                               .text = _lexer.currentLiteral(),
                               .range = rangeOf(_lexer.currentRange()),
                               .hasSpaceBefore = _lexer.hasPrecedingSpace() };
    place(token);

    if (auto const* const split = findRow(SplitTokens, token.kind, &SplitToken::whole))
    {
        auto second = splitFirstCharacter(token);
        token.kind = split->first;
        second.kind = split->second;
        second.serial = ++_serial;
        _pending.push_back(std::move(second));
        return token;
    }

    // The lexer has a kind for each of its keywords, and leaves others to the parser. Here all are
    // words, since any of them can be the name of a field.
    if (std::ranges::contains(LexerWords, token.kind))
        token.kind = Token::Identifier;
    if (token.kind == Token::Identifier)
    {
        if (auto const* const info = findWord(token.text))
            token.word = info->word;
        else if (!isNameText(token.text))
            token.kind = Token::Invalid;
    }
    return token;
}

/// A comment over several lines that ends before a token takes no part in the layout: the token counts
/// as if it stood where the comment starts.
/// @return The line on which the token counts.
uint32_t TokenCursor::layoutLineOf(SyntaxToken const& token) noexcept
{
    // Each comment is looked at once, since a line can have many.
    auto const& comments = _lexer.comments();
    for (auto const& comment: comments | std::views::drop(_comments.count))
    {
        if (comment.style != CommentStyle::FSharp)
            continue;
        auto const range = rangeOf(comment.location);
        if (range.line != _comments.endLine)
            _comments.line = range.line;
        _comments.endLine = range.endLine;
    }
    _comments.count = comments.size();
    return token.range.line == _comments.endLine ? _comments.line : token.range.line;
}

void TokenCursor::place(SyntaxToken& token) noexcept
{
    token.serial = ++_serial;
    token.layoutColumn = token.range.column;
    // A string fragment touches the token before it. If it starts with a line break, the lexer
    // reports the line below.
    if (token.kind == Token::StringFragment)
    {
        token.range.line = _lastRead.endLine;
        token.range.column = _lastRead.endColumn;
    }

    auto const line = layoutLineOf(token);
    token.isFirstOnLine = line > _lastRead.endLine;
    token.lineColumn = _lineColumn;
    token.lineSerial = _lineSerial;
    _lastRead = token.range;
    if (!token.isFirstOnLine)
        return;

    token.hasSpaceBefore = true;
    auto const text = textOf(line - 1);
    token.hasTabInIndent = text.substr(0, text.find_first_not_of(Blanks)).contains('\t');
    token.layoutColumn = widthOfIndentation(text) + 1;
    token.lineColumn = _lineColumn = token.layoutColumn;
    token.lineSerial = _lineSerial = token.serial;
}

std::string shownText(SyntaxToken const& token)
{
    auto const* const shown = findRow(ShownTokens, token.kind, &ShownToken::kind);
    if (shown == nullptr)
        return token.text.empty() ? std::string { tos(token.kind) } : token.text;

    return std::format("{}{}{}", shown->prefix, token.text, shown->suffix);
}

std::string describe(SyntaxToken const& token)
{
    if (token.kind == Token::EndOfInput)
        return "the end of the file";

    auto text = shownText(token);
    if (text.size() > MaxShownText)
    {
        // Do not cut through a character.
        auto length = std::size_t { 0 };
        while (length < MaxShownText)
            length += firstCharacterOf(std::string_view { text }.substr(length)).length;
        text = std::format("{}…", std::string_view { text }.substr(0, length));
    }
    return token.kind == Token::String ? std::format("the string {}", text) : std::format("'{}'", text);
}

} // namespace endo::frontend::syntax
