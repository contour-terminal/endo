// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <memory>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/PromptWords.hpp>
#include <frontend/syntax/StringEscape.hpp>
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

    /// How much of a token a message shows, in bytes.
    constexpr auto MaxShownText = std::size_t { 40 };

    constexpr auto EndOfText = static_cast<char32_t>(-1);

    /// The characters that indentation consists of.
    constexpr auto IndentBlanks = std::string_view { " \t" };

    /// Reads a text from a given line on, without copying it.
    class TextSource final: public Source
    {
      public:
        /// @param text The text; it must outlive the source.
        /// @param offset Where to start.
        /// @param start The line and column of that place, counted from 0.
        /// @param prefix What to read before; it takes no place in the text.
        TextSource(std::string_view text, std::size_t offset, LineColumn start, std::string prefix = {}):
            _text { text }, _start { offset }, _startPlace { start }, _prefix { std::move(prefix) }
        {
            rewind();
        }

        void rewind() override
        {
            _offset = _start;
            _prefixOffset = 0;
            _location.line = _startPlace.line;
            _location.column = _startPlace.column;
        }

        [[nodiscard]] char32_t readChar() override
        {
            if (_prefixOffset < _prefix.size())
                return static_cast<char32_t>(_prefix[_prefixOffset++]);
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
            if (_prefixOffset < _prefix.size())
                return static_cast<char32_t>(_prefix[_prefixOffset]);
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
        LineColumn _startPlace;
        std::string _prefix; ///< ASCII only.
        std::size_t _prefixOffset = 0;
        std::size_t _offset = 0;
        SourceLocation _location;
    };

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

    /// The tokens that can be the end of a part of a word in a command.
    constexpr auto WordParts = std::array {
        Token::Identifier, Token::String,     Token::DblQuoteEnd,     Token::FStringEnd,
        Token::RndClose,   Token::DollarName, Token::DollarBraceName, Token::DollarQuestion,
    };

    /// The tokens in a string whose source matters: the lexer removes the backslashes, so its text does not
    /// tell whether a `$` stands for itself.
    constexpr auto StringParts = std::array {
        Token::StringFragment,   Token::DollarName,     Token::DollarBraceName, Token::DollarBraceParam,
        Token::DollarNumber,     Token::DollarRndOpen,  Token::DollarNot,       Token::DollarDollar,
        Token::DollarDblRndOpen, Token::DollarQuestion, Token::Backtick,        Token::Invalid,
    };

    /// The tokens behind which a part of a line of the prompt can start on the same line.
    constexpr auto PartSeparators = std::array { Token::Semicolon, Token::AmpAmp, Token::PipePipe };

    /// @param character A character.
    /// @return Whether it can stand in a bare word of a command. Braces and brackets can only in pairs.
    [[nodiscard]] constexpr bool isWordCharacter(char32_t character) noexcept
    {
        constexpr auto FirstBehindAscii = char32_t { 0x7F };
        return character < FirstBehindAscii
                   ? character > U' ' && !std::u32string_view { U"|<>()'\"`;&$" }.contains(character)
                   : isNameCharacter(character);
    }

    /// @param text The text from a character of a command on.
    /// @return Whether that is a `$` that stands for itself, as in `a$` and `$.x`.
    [[nodiscard]] bool isPlainDollar(std::string_view text) noexcept
    {
        return text.starts_with('$') && replacedAtStart(text).empty() && !text.starts_with("$'")
               && !text.starts_with("$\"");
    }

    /// @param gap What stands between two tokens.
    /// @return Whether they touch each other: a `\` at the end of a line disappears together with the end.
    [[nodiscard]] bool isTouching(std::string_view gap) noexcept
    {
        while (gap.starts_with(LineContinuation))
            gap.remove_prefix(LineContinuation.size());
        return gap.empty();
    }

    /// @param comment A comment up to the end of the line.
    /// @return Whether something touches its `//`, as in `//server/share` and `//*`, or if it is only
    /// slashes.
    ///         It could be an argument, and a command must not lose one without a word.
    [[nodiscard]] bool isPathInComment(std::string_view comment) noexcept
    {
        if (!comment.starts_with("//"))
            return false;
        auto const behind = comment.find_first_not_of('/');
        return behind == std::string_view::npos || !IndentBlanks.contains(comment[behind]);
    }

    /// @param kind A token.
    /// @param before The number of braces that are open before it, see SyntaxToken::holeBraces.
    /// @return The number of them behind it.
    [[nodiscard]] constexpr uint32_t holeBracesBehind(Token kind, uint32_t before) noexcept
    {
        if (kind == Token::FStringExprStart)
            return 1;
        if (before == 0 || kind == Token::FStringExprEnd)
            return 0;
        return before + static_cast<uint32_t>(kind == Token::BraceOpen)
               - static_cast<uint32_t>(kind == Token::BraceClose);
    }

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
        rest.pathBefore.reset();
        token.range.endLine = token.range.line;
        token.range.endColumn = rest.range.column;
        return rest;
    }
} // namespace

WordInfo const* findWord(std::string_view text) noexcept
{
    return findRow(Words, text, &WordInfo::text);
}

bool isNameText(std::string_view text) noexcept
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

TokenCursor::TokenCursor(std::string source, Dialect dialect):
    _dialect { dialect },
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
    _previous = predecessorOf(_current);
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
    _current.text.clear();
    auto rest = splitFirstCharacter(_current);
    _current.kind = pair->first;
    rest.kind = pair->second;
    _pending.push_front(std::move(rest));
}

void TokenCursor::splitEqual()
{
    auto const name = _current.text.substr(0, _current.text.find('='));
    if (_current.kind != Token::Invalid || name.size() == _current.text.size() || !isNameText(name))
        return;
    _current.kind = Token::Identifier;
    _current.text = name;
    _current.range.endColumn = _current.range.column;
    for (auto rest = std::string_view { name }; !rest.empty(); ++_current.range.endColumn)
        rest.remove_prefix(firstCharacterOf(rest).length);
    readBehind(predecessorOf(_current), _mode);
}

void TokenCursor::rereadTick()
{
    if (_mode == ReadMode::Command || !isAtLineStart() || characterAt(_current.range) != U'\''
        || !_pending.empty())
        return;
    _lexer = lexerAt(std::size_t { _current.range.line } - 1);
    _comments = {};
    forgetComments(_current.range.line, 1);
    _isAtStart = true;
    _isLexerBehind = false;
    _last = {};
    --_serial;
    _current = read();
}

bool TokenCursor::isAtLineStart() const noexcept
{
    auto const indentation = textOf(_current.range.line - 1).find_first_not_of(IndentBlanks);
    return _current.isFirstOnLine && indentation == _current.range.column - std::size_t { 1 };
}

void TokenCursor::restartBelow(uint32_t line, std::span<uint32_t const> columns, uint32_t lastRead)
{
    // Lines count from 1 outside and from 0 here, so `line` is the index of the line below.
    auto const startsStatement = [&](std::size_t index) {
        auto text = textOf(index);
        auto const column = widthOfIndentation(text) + 1;
        text.remove_prefix(std::min(text.find_first_not_of(IndentBlanks), text.size()));
        return !text.empty() && !std::string_view { "#)]}" }.contains(text.front()) && !text.starts_with("//")
               && std::ranges::contains(columns, column);
    };
    auto const below = std::views::iota(std::min<std::size_t>(line, _lines.size()), _lines.size());
    auto const found = std::ranges::find_if(below, startsStatement);
    auto const start = found != below.end() ? *found : _lines.size();
    findSkippedComments(std::min<std::size_t>(lastRead, start), start);
    _lexer = lexerAt(start);
    _comments = {};
    _isAtStart = true;
    _pending.clear();
    _last = {};
    _mode = ReadMode::Expression;
    _isLexerBehind = false;
    _current = read();
}

/// Pairs each `(*` with its `*)` from the text only, also in strings, since where the parser gave up it is
/// not known what is one.
/// @return For each line, the last line of a comment that starts there; the line itself if there is none. The
///         first element is for line 1.
std::vector<uint32_t> TokenCursor::commentEnds() const
{
    auto ends = std::views::iota(uint32_t { 1 }, static_cast<uint32_t>(_lines.size()) + 1)
                | std::ranges::to<std::vector>();
    auto open = std::vector<uint32_t> {}; // the line of each
    for (auto const line: std::views::iota(uint32_t { 1 }, static_cast<uint32_t>(_lines.size()) + 1))
    {
        auto text = textOf(line - 1);
        while (text.size() > 1)
        {
            auto const isOpening = text.starts_with("(*");
            auto const isClosing = text.starts_with("*)");
            if (isOpening)
                open.push_back(line);
            if (isClosing && !open.empty())
            {
                ends[open.back() - 1] = line;
                open.pop_back();
            }
            text.remove_prefix(isOpening || isClosing ? 2 : 1);
        }
    }
    return ends;
}

uint32_t TokenCursor::nextLineInBlock(uint32_t line, uint32_t column)
{
    if (_commentEnds.empty())
        _commentEnds = commentEnds();
    auto const count = static_cast<uint32_t>(_lines.size());
    auto const isStart = [&](uint32_t each) {
        auto const text = textBehindIndentation(each);
        return !text.empty() && !text.starts_with('#') && !text.starts_with("//") && !text.starts_with("(*")
               && columnOfLine(each) <= column;
    };
    do
        line = (line == 0 || line > count ? line : _commentEnds[line - 1]) + 1;
    while (line <= count && !isStart(line));
    return std::min(line, count + 1);
}

std::string_view TokenCursor::textBehindIndentation(uint32_t line) const noexcept
{
    auto text = textOf(line - 1);
    text.remove_prefix(std::min(text.find_first_not_of(Blanks), text.size()));
    return text;
}

uint32_t TokenCursor::columnOfLine(uint32_t line) const noexcept
{
    return widthOfIndentation(textOf(line - 1)) + 1;
}

TokenCursor::Predecessor TokenCursor::predecessorOf(SyntaxToken const& token) noexcept
{
    return { .range = token.range,
             .kind = token.kind,
             .lineColumn = token.lineColumn,
             .lineSerial = token.lineSerial,
             .holeBraces = token.holeBraces };
}

void TokenCursor::setMode(ReadMode mode)
{
    // If the lexer has just read the current token, it knows better what stands behind it: the start of a
    // string, for example.
    if (_pending.empty() && !_isLexerBehind)
        _mode = mode;
    else if (mode != _mode || !_pending.empty())
        readBehind(predecessorOf(_current), mode);
}

void TokenCursor::reread(ReadMode mode)
{
    readBehind(_previous, mode);
    _current = read();
}

void TokenCursor::endCommand()
{
    _commandEnd = _previous.range;
    reread(ReadMode::Expression);
}

std::optional<RawString> TokenCursor::takeQuoted(ReadMode behind)
{
    auto const last = std::exchange(_last, predecessorOf(_current));
    auto const start = endOfLast();
    _last = last;
    auto const rest = std::string_view { _text }.substr(start.offset);
    auto const length = quotedLength(rest);
    if (!length)
        return std::nullopt;
    auto const text = rest.substr(0, *length);
    auto const end = placeBehind(text, { .line = start.line, .column = start.column });
    auto quote = predecessorOf(_current);
    quote.kind = Token::DblQuoteEnd;
    quote.range = {
        .line = end.line, .column = end.column, .endLine = end.line, .endColumn = end.column + 1
    };
    _previousRange = quote.range;
    _previousText = "\"";
    _previous = quote;
    reread(behind);
    return RawString {
        .text = std::string { text },
        .range = { .line = start.line, .column = start.column, .endLine = end.line, .endColumn = end.column }
    };
}

TokenCursor::Mark TokenCursor::mark() const
{
    return { _previousRange, _previousText, _previous, _mode };
}

void TokenCursor::returnTo(Mark const& mark)
{
    _previousRange = mark._previousRange;
    _previousText = mark._previousText;
    _previous = mark._previous;
    reread(mark._mode);
}

void TokenCursor::jumpInto(SourceRange const& place)
{
    _previous.kind = Token::StringFragment;
    _previous.range = {
        .line = place.line, .column = place.column, .endLine = place.line, .endColumn = place.column
    };
    _previousRange = _previous.range;
    reread(ReadMode::Command);
}

std::optional<RawString> TokenCursor::takeHereDocument(HereDelimiter const& delimiter)
{
    // The text starts in the next line, whatever is open there.
    auto const behind = std::size_t { _previousRange.line };
    auto first = std::max(behind, _takenLines);
    auto const indentationOf = [&](std::size_t index) {
        auto const line = textOf(index);
        return delimiter.tabs == TabHandling::Remove ? std::min(line.find_first_not_of('\t'), line.size())
                                                     : std::size_t { 0 };
    };
    auto const below = std::views::iota(std::min(first, _lines.size()), _lines.size());
    auto const found = std::ranges::find_if(below, [&](std::size_t index) {
        auto const isJoined = delimiter.expansion == HereExpansion::Expanded && index > first
                              && joinsNextLine(textOf(index - 1));
        return !isJoined && textOf(index).substr(indentationOf(index)) == delimiter.text;
    });
    if (found == below.end())
        return std::nullopt;
    auto const index = *found;

    // The tabs leave the source itself, since a `$(…)` in the text is read where it stands. From the last
    // line on, so that the offsets of the lines above stay right.
    for (auto const line: std::views::iota(first, index + 1) | std::views::reverse)
        if (auto const tabs = indentationOf(line); tabs > 0)
            _text.erase(_lines[line].offset, tabs);
    _lines = linesOf(_text);
    _takenLines = index + 1;
    _taken.push_back({ .word = _previousRange,
                       .first = static_cast<uint32_t>(first + 1),
                       .last = static_cast<uint32_t>(index + 1) });
    _hereLines = std::pair { first, index };
    _known = { .offset = 0, .line = 1, .column = 1 };
    reread(_mode);
    auto const start = _lines[first].offset;
    return RawString { .text = _text.substr(start, _lines[index].offset - start),
                       .range = { .line = static_cast<uint32_t>(first + 1),
                                  .column = 1,
                                  .endLine = static_cast<uint32_t>(index + 1),
                                  .endColumn = 1 } };
}

std::string_view TokenCursor::textBelow(SourceRange const& place) const noexcept
{
    auto const behind = std::max(std::size_t { place.line }, _takenLines);
    return behind < _lines.size() ? std::string_view { _text }.substr(_lines[behind].offset)
                                  : std::string_view {};
}

void TokenCursor::dropHereDocument()
{
    if (!_hereLines)
        return;
    auto const [first, index] = *std::exchange(_hereLines, std::nullopt);
    auto const start = _lines[first].offset;
    auto const end = _lines[index].offset + textOf(index).size();
    _text.replace(start, end - start, std::string(index - first, '\n'));
    _lines = linesOf(_text);
    _known = { .offset = 0, .line = 1, .column = 1 };
    _comments = {};
    _continuedLine = 0;
    reread(_mode);
}

void TokenCursor::startPart()
{
    _partSeparator = _previous.range;
    auto const last = std::exchange(_last, _previous);
    auto const end = endOfLast();
    auto const isContinued = behindContinuations(end).offset != end.offset;
    auto const start = skipBlanksAndComments(end, ReadMode::Expression);
    _last = last;
    _partStart = start.offset;
    if (std::string_view { _text }.substr(start.offset).starts_with("//"))
        reread(ReadMode::Command);
    else if (isContinued)
        reread(ReadMode::Expression);
}

bool TokenCursor::hasPathBehind()
{
    auto const last = std::exchange(_last, predecessorOf(_current));
    auto const start = skipBlanksAndComments(endOfLast(), ReadMode::Expression);
    _last = last;
    auto const rest = std::string_view { _text }.substr(start.offset);
    return rest.starts_with("//") && !startsLineComment(rest);
}

/// Goes back, so that the next token that is read is the one behind the given one.
void TokenCursor::readBehind(Predecessor const& token, ReadMode mode)
{
    _pending.clear();
    // What was read in the other mode as a comment can be a part of a word, and the other way round.
    forgetComments(token.range.endLine, token.range.endColumn);
    _last = token;
    _mode = mode;
    _isLexerBehind = true;
    _pathInComment.reset();
}

void TokenCursor::setTickMeaning(TickMeaning meaning) noexcept
{
    _ticks = meaning;
    _lexer.setTickMeaning(meaning);
}

/// @return A place that is in the source.
TokenCursor::Position const& TokenCursor::locate(uint32_t line, uint32_t column) noexcept
{
    // Walk on from the last place, since a line can be long and have many tokens.
    if (_known.line != line || _known.column > column)
        _known = { .offset = _lines[line - 1].offset, .line = line, .column = 1 };
    while (_known.column < column && _known.offset < _text.size())
    {
        _known.offset += firstCharacterOf(std::string_view { _text }.substr(_known.offset)).length;
        ++_known.column;
    }
    return _known;
}

/// @return Where the last token that was read ends.
TokenCursor::Position TokenCursor::endOfLast() noexcept
{
    // In front of the first token stands nothing.
    return locate(std::max(_last.range.endLine, uint32_t { 1 }), _last.range.endColumn);
}

/// Makes the lexer read on at a place.
void TokenCursor::moveLexer(Position const& position)
{
    // The lexer cannot be told that it is in the hole of a string, so it reads the start of one first.
    auto prefix = std::string {};
    if (_last.holeBraces > 0)
        prefix = "$\"{";
    for ([[maybe_unused]] auto const brace: std::views::iota(uint32_t { 1 }, std::max(1U, _last.holeBraces)))
        prefix += " {";
    startLexer(position, std::move(prefix));
    // The first token of the prefix has been read, and the braces are the others.
    for ([[maybe_unused]] auto const brace: std::views::iota(uint32_t { 0 }, _last.holeBraces))
        _lexer.nextToken();
    _isAtStart = _last.holeBraces == 0;
}

/// Starts a new lexer at a place, which reads the first token.
/// @param position The place.
/// @param prefix What it reads before.
void TokenCursor::startLexer(Position const& position, std::string prefix)
{
    auto const start = LineColumn { .line = static_cast<int>(position.line) - 1,
                                    .column = static_cast<int>(position.column) - 1 };
    _lexer = Lexer { std::make_unique<TextSource>(_text, position.offset, start, std::move(prefix)),
                     { .collectComments = true, .start = LexerStart::FSharp, .tickMeaning = _ticks } };
    _isLexerBehind = false;
    _comments.count = 0;
}

/// The lexer does not know `\u{…}`: in an interpolated string, its brace would start a hole. Reads on behind
/// the brace and adds what stands there to the fragment.
/// @param fragment The last token that was read, a part of a string.
void TokenCursor::joinCodePoints(SyntaxToken& fragment)
{
    // Whether a part ends before the brace of `\u{`, and the backslash is not itself escaped.
    auto const isInCodePoint = [&](Position const& position) {
        constexpr auto NameLength = CodePointStart.size() - 1;
        auto const text = std::string_view { _text };
        if (position.offset < NameLength
            || !text.substr(position.offset - NameLength).starts_with(CodePointStart))
            return false;
        auto const before = text.substr(0, position.offset - 1);
        return (before.size() - (before.find_last_not_of('\\') + 1)) % 2 == 1;
    };
    auto position = endOfLast();
    while (isInCodePoint(position))
    {
        ++position.offset;
        ++position.column;
        startLexer(position, "$\"");
        _lexer.nextToken();
        auto const isMore = _lexer.currentToken() == Token::StringFragment;
        auto const range = rangeOfRead();
        fragment.range.endLine = isMore ? range.endLine : position.line;
        fragment.range.endColumn = isMore ? range.endColumn : position.column;
        fragment.text += '{';
        if (isMore)
            fragment.text += _lexer.currentLiteral();
        // Anything else is the next token.
        _isAtStart = !isMore;
        _last = predecessorOf(fragment);
        position = endOfLast();
    }
}

/// @param start Where a `(*` stands.
/// @return The place behind the end of the comment, or nothing if it is not closed.
std::optional<TokenCursor::Position> TokenCursor::behindComment(Position const& start) const noexcept
{
    auto position = start;
    auto depth = 0;
    while (position.offset < _text.size())
    {
        auto const rest = std::string_view { _text }.substr(position.offset);
        if (rest.starts_with("(*") || rest.starts_with("*)"))
        {
            depth += rest.front() == '(' ? 1 : -1;
            position.offset += 2;
            position.column += 2;
            if (depth == 0)
                return position;
            continue;
        }
        auto const [character, length] = firstCharacterOf(rest);
        position.offset += length;
        position.column = character == U'\n' ? 1 : position.column + 1;
        position.line += character == U'\n' ? 1 : 0;
    }
    return std::nullopt;
}

/// @return Whether a part of a line of the prompt can start at a place behind the last token: on a line below
/// it,
///         or behind a separator.
bool TokenCursor::canStartPart(Position const& position) const noexcept
{
    auto const isBelow = position.line > _last.range.endLine && position.line != _continuedLine;
    return isBelow || isBehindSeparator();
}

/// @return Whether the last token stands in front of a part of the line.
bool TokenCursor::isBehindSeparator() const noexcept
{
    return _last.range == _partSeparator || std::ranges::contains(PartSeparators, _last.kind);
}

/// @param mode How the source behind the last token is read.
/// @return Whether a `\` at the end of a line continues the line there: in a command, behind its last word,
/// and
///         in front of a part.
bool TokenCursor::canContinueLine(ReadMode mode) const noexcept
{
    return _dialect == Dialect::Prompt
           && (mode == ReadMode::Command || _last.range == _commandEnd || isBehindSeparator());
}

/// @param position Where the last token ends.
/// @return The place behind each `\` at the end of a line that follows the token, if the lexer would stop at
///         it. Otherwise the given place.
TokenCursor::Position TokenCursor::behindContinuations(Position const& position)
{
    auto rest = std::string_view { _text }.substr(position.offset);
    rest.remove_prefix(std::min(rest.find_first_not_of(IndentBlanks), rest.size()));
    if (!canContinueLine(ReadMode::Expression) || !rest.starts_with(LineContinuation))
        return position;
    return skipBlanksAndComments(position, ReadMode::Expression);
}

/// Tells whether a comment starts at a place behind the last token that is not in the middle of a word.
/// @param position The place.
/// @param mode How the source is read there. At the prompt, a word of a command can start with `//` or `(*`:
///             the first is a path, and other shells have patterns like the second.
/// @return Whether one does.
bool TokenCursor::startsComment(Position const& position, ReadMode mode) const noexcept
{
    auto const rest = std::string_view { _text }.substr(position.offset);
    if (rest.starts_with('#'))
        return true;
    if (!rest.starts_with("//") && !rest.starts_with("(*"))
        return false;
    // What stands in front of a part does so in every mode.
    if (_dialect == Dialect::File || position.offset < _partStart)
        return true;
    if (canStartPart(position))
        return rest.starts_with("(*") || startsLineComment(rest);
    return mode == ReadMode::Expression;
}

/// @param position Where the last token ends.
/// @param mode How the source is read there. Comments are kept only in a command: in an expression this only
///             looks ahead, and the lexer finds them.
/// @return Where the next one starts, or a comment that is not closed.
TokenCursor::Position TokenCursor::skipBlanksAndComments(Position position, ReadMode mode)
{
    // Directly behind a part of a word, `#` and `//` belong to the word.
    auto const isBehindWord = mode == ReadMode::Command && std::ranges::contains(WordParts, _last.kind);
    auto start = position.offset;
    while (position.offset < _text.size())
    {
        auto const rest = std::string_view { _text }.substr(position.offset);
        auto const isInWord = isBehindWord && position.offset == start && !rest.starts_with("(*");
        if (rest.starts_with(LineContinuation) && canContinueLine(mode))
        {
            auto const next = Position { .offset = position.offset + LineContinuation.size(),
                                         .line = position.line + 1,
                                         .column = 1 };
            noteComment({ .line = position.line,
                          .column = position.column,
                          .endLine = next.line,
                          .endColumn = next.column });
            _continuedLine = next.line;
            if (position.offset == start)
                start = next.offset;
            position = next;
            continue;
        }
        if (rest.front() == ' ' || rest.front() == '\t')
        {
            ++position.offset;
            ++position.column;
        }
        else if (rest.front() == '\n')
        {
            position = { .offset = position.offset + 1, .line = position.line + 1, .column = 1 };
        }
        else if (isInWord || !startsComment(position, mode))
        {
            break;
        }
        else if (rest.starts_with("(*"))
        {
            auto const end = behindComment(position);
            if (!end)
                return position;
            auto const comment = SourceRange { .line = position.line,
                                               .column = position.column,
                                               .endLine = end->line,
                                               .endColumn = end->column };
            if (mode == ReadMode::Command)
                keepComment(comment, CommentForm::Block);
            else
                noteComment(comment);
            position = *end;
        }
        else
        {
            auto const length = std::min(rest.find('\n'), rest.size());
            // Only the end of the line or file follows.
            auto const endColumn = _lines[position.line - 1].length + 1;
            auto const range = SourceRange { .line = position.line,
                                             .column = position.column,
                                             .endLine = position.line,
                                             .endColumn = endColumn };
            notePath(range);
            if (mode == ReadMode::Command)
                keepComment(range, CommentForm::Line);
            position.offset += length;
            position.column = endColumn;
        }
    }
    return position;
}

/// @param position Where a word of a command can start.
/// @param place Where that is in the argument.
/// @return Where the word ends; the same place if there is none.
TokenCursor::Position TokenCursor::endOfWord(Position position, WordPosition place) const noexcept
{
    auto const text = std::string_view { _text };
    auto const isEscaping = hasEscapes(text.substr(position.offset), place, _dialect);
    auto const begin = position.offset;
    auto braces = 0;
    auto brackets = 0;
    while (position.offset < text.size())
    {
        auto const rest = text.substr(position.offset);
        if (isEscaping && rest.starts_with(LineContinuation) && !isDriveValue(text.substr(begin)))
        {
            position = { .offset = position.offset + LineContinuation.size(),
                         .line = position.line + 1,
                         .column = 1 };
            continue;
        }
        if (isEscaping && startsEscape(rest))
        {
            // The bracket that belongs to `\[` or `\{` is a part of the word, too.
            braces += static_cast<int>(rest[1] == '{');
            brackets += static_cast<int>(rest[1] == '[');
            position.offset += EscapeLength;
            position.column += EscapeLength;
            continue;
        }
        auto const character = firstCharacterOf(rest);
        braces += static_cast<int>(character.value == U'{') - static_cast<int>(character.value == U'}');
        auto const isCloser =
            character.value == U']' && !isFirstInSet(text.substr(begin), position.offset - begin);
        brackets += static_cast<int>(character.value == U'[') - static_cast<int>(isCloser);
        auto const isInWord =
            isWordCharacter(character.value) || (_dialect == Dialect::Prompt && isPlainDollar(rest));
        if (!isInWord || braces < 0 || brackets < 0)
            break;
        position.offset += character.length;
        ++position.column;
    }
    return position;
}

/// Reads a bare word of a command, or a `(` that would start a comment elsewhere. If something else follows,
/// moves the lexer there.
std::optional<SyntaxToken> TokenCursor::readWord()
{
    auto const end = endOfLast();
    _pathInComment.reset();
    auto const start = skipBlanksAndComments(end, ReadMode::Command);
    _isTouched = isTouching(std::string_view { _text }.substr(end.offset, start.offset - end.offset));
    auto const isBehindString = _isTouched && std::ranges::contains(WordParts, _last.kind);
    auto const wordEnd = endOfWord(start, isBehindString ? WordPosition::BehindString : WordPosition::Start);
    // The lexer would skip a comment here.
    if (std::string_view { _text }.substr(start.offset).starts_with("(*") && _dialect == Dialect::Prompt)
    {
        auto bracket = SyntaxToken { .kind = Token::RndOpen,
                                     .range = { .line = start.line,
                                                .column = start.column,
                                                .endLine = start.line,
                                                .endColumn = start.column + 1 },
                                     .holeBraces = _last.holeBraces,
                                     .hasSpaceBefore = !_isTouched };
        _isLexerBehind = true;
        place(bracket);
        return bracket;
    }
    if (wordEnd.offset == start.offset)
    {
        moveLexer(start);
        return std::nullopt;
    }
    auto word = SyntaxToken { .kind = Token::Identifier,
                              .text = _text.substr(start.offset, wordEnd.offset - start.offset),
                              .range = { .line = start.line,
                                         .column = start.column,
                                         .endLine = wordEnd.line,
                                         .endColumn = wordEnd.column },
                              .holeBraces = _last.holeBraces,
                              .hasSpaceBefore = !_isTouched,
                              .isBareWord = true };
    if (auto const* const info = findWord(word.text))
        word.word = info->word;
    _isLexerBehind = true;
    place(word);
    return word;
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

std::string_view TokenCursor::sourceBefore(SourceRange const& place) const noexcept
{
    auto const behind = sourceBehind(place);
    return std::string_view { _text.data(), behind.data() };
}

std::string_view TokenCursor::sourceBehind(SourceRange const& place) const noexcept
{
    auto const rest = restOfLine(place);
    return std::string_view { _text }.substr(static_cast<std::size_t>(rest.data() - _text.data()));
}

std::string_view TokenCursor::restOfLine(SourceRange const& range) const noexcept
{
    auto line = textOf(range.line - 1);
    auto column = uint32_t { 1 };
    // Tokens are asked for one after the other, so the last known place is near.
    if (_known.line == range.line && _known.column <= range.column)
    {
        line.remove_prefix(std::min(_known.offset - _lines[range.line - 1].offset, line.size()));
        column = _known.column;
    }
    while (column < range.column && !line.empty())
    {
        line.remove_prefix(firstCharacterOf(line).length);
        ++column;
    }
    return line;
}

std::string TokenCursor::textUpTo(SourceRange const& range, uint32_t endLine) const
{
    if (range.line >= endLine)
        return {};
    auto text = std::string { restOfLine(range) } + '\n';
    for (auto const index: std::views::iota(range.line, endLine - 1))
        text.append(textOf(index)).push_back('\n');
    return text;
}

char32_t TokenCursor::characterAt(SourceRange const& range) const noexcept
{
    auto const rest = restOfLine(range);
    return rest.empty() ? EndOfText : firstCharacterOf(rest).value;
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
    if (!source.contains("\r\n"))
        return source;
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
        // A line of the prompt is read for each of its parts, so the usual characters have to be fast.
        auto const isAscii = static_cast<unsigned char>(text[offset]) < 0x80;
        auto const [character, length] =
            isAscii ? DecodedCharacter { .value = static_cast<char32_t>(text[offset]), .length = 1 }
                    : firstCharacterOf(text.substr(offset));
        offset += length;
        if (character == U'\n')
        {
            lines.push_back({ .offset = offset, .length = 0, .directionChange = 0 });
            continue;
        }
        auto& line = lines.back();
        ++line.length;
        if (!isAscii && line.directionChange == 0 && lookOf(character) == CharacterLook::DirectionChange)
            line.directionChange = line.length;
    }
    return lines;
}

Lexer TokenCursor::lexerAt(std::size_t line) const
{
    auto const offset = line < _lines.size() ? _lines[line].offset : _text.size();
    // The start of a line behind the last one does not exist, so stay in the last one.
    return Lexer {
        std::make_unique<TextSource>(
            _text, offset, LineColumn { .line = static_cast<int>(std::min(line, _lines.size() - 1)) }),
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

/// @return The range of the token that the lexer has read.
SourceRange TokenCursor::rangeOfRead() const noexcept
{
    auto const& location = _lexer.currentRange();
    auto range = rangeOf(location);
    // What stands behind a fragment is part of the string, so a line break at its end belongs to it.
    if (_lexer.currentToken() == Token::StringFragment && location.end.column == 0)
    {
        range.endLine = static_cast<uint32_t>(location.end.line) + 1;
        range.endColumn = 1;
    }
    return range;
}

SyntaxToken TokenCursor::read()
{
    if (_mode == ReadMode::Command)
    {
        if (auto word = readWord())
            return std::move(*word);
    }
    else if (_isLexerBehind)
    {
        moveLexer(behindContinuations(endOfLast()));
    }
    do
    {
        if (!_isAtStart)
            _lexer.nextToken();
        _isAtStart = false;
    } while (_lexer.currentToken() == Token::LineFeed);

    auto token = SyntaxToken { .kind = _lexer.currentToken(),
                               .text = _lexer.currentLiteral(),
                               .range = rangeOfRead(),
                               .holeBraces = holeBracesBehind(_lexer.currentToken(), _last.holeBraces),
                               .hasSpaceBefore = _lexer.hasPrecedingSpace() };
    if (_mode == ReadMode::Command)
        token.hasSpaceBefore = !_isTouched;
    // The first token after a restart has none before it, and is in no string.
    if (_last.range.endLine != 0 && std::ranges::contains(StringParts, token.kind))
        token.source = std::string_view { _text }.substr(endOfLast().offset);
    place(token);
    if (token.kind == Token::StringFragment)
        joinCodePoints(token);
    if (token.kind == Token::NotEqual)
        token.text = _text.substr(endOfLast().offset - 2, 2); // `!=` or `<>`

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
uint32_t TokenCursor::layoutLineOf(SyntaxToken const& token)
{
    // Each comment is looked at once, since a line can have many.
    auto const& comments = _lexer.comments();
    for (auto const& comment: comments | std::views::drop(_comments.count))
    {
        keepComment(comment);
        if (comment.style != CommentStyle::FSharp)
            notePath(rangeOf(comment.location));
    }
    _comments.count = comments.size();
    return token.range.line == _comments.endLine ? _comments.line : token.range.line;
}

/// Connects a `(* … *)` with those before it.
void TokenCursor::noteComment(SourceRange const& range) noexcept
{
    if (range.line != _comments.endLine)
        _comments.line = range.line;
    _comments.endLine = range.endLine;
}

/// Remembers a comment up to the end of the line if it could be a path. Of several, one behind a token counts
/// first, and then the one that is furthest right. At the prompt, a path in a command is never read as a
/// comment.
void TokenCursor::notePath(SourceRange const& range) noexcept
{
    if (_dialect == Dialect::Prompt || !isPathInComment(restOfLine(range)))
        return;
    auto const line = range.line == _comments.endLine ? _comments.line : range.line;
    auto const column = line > _last.range.endLine ? widthOfIndentation(textOf(line - 1)) + 1 : 0;
    // Editors remove the space behind a `//` that is alone on its line.
    if (column != 0 && restOfLine(range).find_first_not_of("/ \t\r") == std::string_view::npos)
        return;
    if (_pathInComment
        && (_pathInComment->layoutColumn == 0 || (column != 0 && column <= _pathInComment->layoutColumn)))
        return;
    _pathInComment = { .range = { .line = range.line,
                                  .column = range.column,
                                  .endLine = range.line,
                                  .endColumn = range.column + 2 },
                       .layoutColumn = column };
}

/// Adds a comment to those of the file. One in `(* … *)` also counts for the layout.
void TokenCursor::keepComment(SourceRange const& range, CommentForm form)
{
    if (form == CommentForm::Block)
        noteComment(range);
    _found.push_back({ .range = range, .form = form, .place = {}, .text = {} });
}

/// Does the same with one that the lexer has read.
void TokenCursor::keepComment(CommentTrivia const& comment)
{
    keepComment(rangeOf(comment.location),
                comment.style == CommentStyle::FSharp ? CommentForm::Block : CommentForm::Line);
}

/// Forgets the comments from a place on, because the source is read again from there.
void TokenCursor::forgetComments(uint32_t line, uint32_t column) noexcept
{
    while (!_found.empty()
           && std::pair { _found.back().range.line, _found.back().range.column }
                  >= std::pair { line, column })
        _found.pop_back();
}

/// Before the source is read on from a line, makes the comments end above it: finds those in the lines that
/// are skipped.
/// @param first The first line that can be skipped, counted from 0.
/// @param line The line, counted from 0; behind the last one if nothing is left to read.
void TokenCursor::findSkippedComments(std::size_t first, std::size_t line)
{
    // The last token can be a string that was not closed and goes on far behind the line.
    auto const isBehind = _last.range.endLine > line;
    if (isBehind)
        forgetComments(static_cast<uint32_t>(first) + 1, 1);
    // A comment that is not closed has all the skipped lines.
    if (endCommentsAbove(line, first))
        return;
    auto const end = line < _lines.size() ? _lines[line].offset : _text.size();
    auto const start = isBehind ? Position { .offset = first < _lines.size() ? _lines[first].offset : end,
                                             .line = static_cast<uint32_t>(first) + 1,
                                             .column = 1 }
                                : endOfLast();
    if (start.offset >= end)
        return;

    // The lexer does not see the lines below, so what is not closed ends there.
    auto lexer =
        Lexer { std::make_unique<TextSource>(std::string_view { _text }.substr(0, end),
                                             start.offset,
                                             LineColumn { .line = static_cast<int>(start.line) - 1,
                                                          .column = static_cast<int>(start.column) - 1 }),
                { .collectComments = true, .start = LexerStart::FSharp, .tickMeaning = _ticks } };
    while (lexer.currentToken() != Token::EndOfInput)
        lexer.nextToken();
    for (auto const& comment: lexer.comments())
        keepComment(comment);
    std::ignore = endCommentsAbove(line, line);
}

/// Makes the last comment end above a line if it reaches it.
/// @param line The line, counted from 0.
/// @param first The first line where it matters whether the comment reaches it.
/// @return Whether it reaches that.
bool TokenCursor::endCommentsAbove(std::size_t line, std::size_t first)
{
    if (_found.empty() || _found.back().range.endLine <= first)
        return false;
    auto& range = _found.back().range;
    if (range.endLine > line)
    {
        range.endLine = static_cast<uint32_t>(line);
        range.endColumn = _lines[line - 1].length + 1;
    }
    return true;
}

std::vector<Comment> TokenCursor::comments()
{
    auto comments = _found;
    auto const text = std::string_view { _text };
    auto const isCode = [&](std::size_t start, std::size_t end) {
        return start < end
               && text.substr(start, end - start).find_first_not_of(Blanks) != std::string_view::npos;
    };

    // Each step looks only at the text between two comments, since a line can have many. So what stands
    // beside a comment is handed on to its neighbour on the same line.
    auto ends = std::vector<std::size_t> {};
    auto starts = std::vector<std::size_t> {};
    auto codeBefore = uint32_t { 0 }; // the line that has code in front of the last comment
    for (auto& comment: comments)
    {
        auto const start = locate(comment.range.line, comment.range.column).offset;
        auto const end = locate(comment.range.endLine, comment.range.endColumn).offset;
        auto const line = _lines[comment.range.line - 1].offset;
        if (isCode(ends.empty() ? line : std::max(line, ends.back()), start))
            codeBefore = comment.range.line;
        comment.text = text.substr(start, end - start);
        comment.place = codeBefore == comment.range.line ? CommentPlace::BehindCode : CommentPlace::OwnLine;
        starts.push_back(start);
        ends.push_back(end);
    }

    auto codeBehind = uint32_t { 0 }; // the line that has code behind the last comment
    auto nextStart = text.size();
    for (auto const& [comment, start, end]: std::views::zip(comments, starts, ends) | std::views::reverse)
    {
        auto const line = comment.range.endLine;
        auto const lineEnd = line < _lines.size() ? _lines[line].offset - 1 : text.size();
        if (isCode(end, std::min(lineEnd, nextStart)))
            codeBehind = line;
        if (codeBehind == line && comment.place == CommentPlace::OwnLine)
            comment.place = CommentPlace::BeforeCode;
        nextStart = start;
    }
    return comments;
}

void TokenCursor::place(SyntaxToken& token)
{
    token.serial = ++_serial;
    token.layoutColumn = token.range.column;
    // A string fragment touches the token before it. If it starts with a line break, the lexer
    // reports the line below.
    if (token.kind == Token::StringFragment)
    {
        token.range.line = _last.range.endLine;
        token.range.column = _last.range.endColumn;
    }

    auto const line = layoutLineOf(token);
    token.pathBefore = std::exchange(_pathInComment, std::nullopt);
    token.isFirstOnLine = line > _last.range.endLine;
    token.lineColumn = _last.lineColumn;
    token.lineSerial = _last.lineSerial;
    if (token.isFirstOnLine)
    {
        token.hasSpaceBefore = true;
        auto const text = textOf(line - 1);
        token.hasTabInIndent = text.substr(0, text.find_first_not_of(IndentBlanks)).contains('\t');
        token.layoutColumn = widthOfIndentation(text) + 1;
        token.lineColumn = token.layoutColumn;
        token.lineSerial = token.serial;
    }
    _last = predecessorOf(token);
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
