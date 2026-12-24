// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <tuple>
#include <utility>

#include <frontend/syntax/PromptRest.hpp>
#include <frontend/syntax/PromptText.hpp>
#include <frontend/syntax/Table.hpp>
#include <frontend/syntax/TokenCursor.hpp>

namespace endo::frontend::syntax
{

namespace
{
    // {{{ Whether something is open

    /// A bracket and what closes it.
    struct BracketPair
    {
        std::string_view open;
        std::string_view close;
    };

    constexpr auto Brackets = std::to_array<BracketPair>({
        { .open = "(", .close = ")" },
        { .open = "[", .close = "]" },
        { .open = "{", .close = "}" },
    });

    /// What ends a word, besides the characters of WordEnds.
    constexpr auto OtherWordEnds = std::string_view { "\n\\[]{}" };

    /// The operators that need something behind them. `||` ends with a `|`.
    constexpr auto OpenOperators = std::to_array<std::string_view>({ "|", "&&", "|>" });

    /// The same behind a word such as `let`.
    constexpr auto OpenInConstructs = std::to_array<std::string_view>({ "=", "->" });
    constexpr auto OpenWords = std::to_array<std::string_view>({ "then", "else", "do", "with", "finally" });

    /// The words that start a construct, although they can be names elsewhere.
    constexpr auto ContextualStarts =
        std::to_array<std::string_view>({ "assert", "assume", "module", "private", "unreachable" });

    /// What a word does to a construct of another shell.
    enum class BlockWordRole : uint8_t
    {
        Opens,         ///< At the start of a line or behind a `;`, whatever follows it.
        OpensAlone,    ///< The same, but only if it is alone on its line; that is right in Endo, too.
        OpensWithIn,   ///< At the start of a part, if ` in` follows.
        OpensWithName, ///< At the start of a line or behind a `;`, if a name follows and no `{`.
        Closes,        ///< At the start of a part.
    };

    struct ShellWord
    {
        std::string_view word;
        std::string_view close; ///< The word that ends the construct.
        BlockWordRole role {};
    };

    constexpr auto ShellWords = std::to_array<ShellWord>({
        { .word = "then", .close = "fi", .role = BlockWordRole::Opens },
        // Another `then` follows, but no other `fi`.
        { .word = "elif", .close = "fi", .role = BlockWordRole::Closes },
        { .word = "fi", .close = "fi", .role = BlockWordRole::Closes },
        { .word = "do", .close = "done", .role = BlockWordRole::Opens },
        { .word = "done", .close = "done", .role = BlockWordRole::Closes },
        { .word = "case", .close = "esac", .role = BlockWordRole::OpensWithIn },
        { .word = "esac", .close = "esac", .role = BlockWordRole::Closes },
        { .word = "try", .close = "with", .role = BlockWordRole::OpensAlone },
        { .word = "with", .close = "with", .role = BlockWordRole::Closes },
        { .word = "finally", .close = "with", .role = BlockWordRole::Closes },
        { .word = "function", .close = "end", .role = BlockWordRole::OpensWithName },
        { .word = "end", .close = "end", .role = BlockWordRole::Closes },
    });

    /// The words that have an `end` in fish, besides `function`. Elsewhere they mean something else, so they
    /// count only in such a function, and not between braces.
    constexpr auto WordsWithEnd =
        std::to_array<std::string_view>({ "begin", "for", "if", "switch", "while" });

    /// A here-document whose lines follow.
    struct Document
    {
        std::string end;        ///< The line that ends it.
        std::size_t place = 0;  ///< Where its operator stands.
        bool isTabbed = false;  ///< Whether tabs in front of that do not count.
        bool isLiteral = false; ///< Whether a `\` at the end of a line means nothing.
    };

    /// @return The first line of a text.
    [[nodiscard]] std::string_view firstLineOf(std::string_view text) noexcept
    {
        return text.substr(0, text.find('\n'));
    }

    /// @return Whether a line ends with a `\` that takes the line break away.
    [[nodiscard]] bool isJoinedBelow(std::string_view line) noexcept
    {
        auto const behind = line.find_last_not_of('\\') + 1;
        return (line.size() - behind) % 2 == 1;
    }

    /// Goes through a text without knowing what its parts are.
    class RestReader
    {
      public:
        explicit RestReader(std::string_view text) noexcept: _text { text } {}

        /// Reads the whole text.
        /// @return What is open at its end.
        [[nodiscard]] RestEnd read()
        {
            while (_position < _text.size())
                if (!readNext())
                    return RestEnd::InText;
            if (!_documents.empty())
            {
                failDocument(_documents.front());
                return RestEnd::InText;
            }
            if (_open.empty())
                return _isHeldBack || isBehindOperator() ? RestEnd::BehindOperator : RestEnd::Closed;
            _unclosed.reset(); // What an empty line has ended matters less.
            noteOpen(_open.front());
            return std::ranges::max(_open, {}, &Open::end).end;
        }

        /// See endo::frontend::syntax::refusedTextIn().
        [[nodiscard]] std::optional<TextPart> readRefusedText()
        {
            auto isAtEnd = false;
            while (_position < _text.size() && !isAtEnd)
            {
                auto const isLineEnd = _text[_position] == '\n';
                if (!readNext())
                    return std::nullopt;
                isAtEnd = isLineEnd && !_isJoined && isBehindRefused();
            }
            return _textStart.transform(
                [this](auto start) { return TextPart { .start = start, .end = _position }; });
        }

        /// See endo::frontend::syntax::isInShellBlock(). Call it once the text is read.
        [[nodiscard]] bool isInShellBlock(std::string_view line) const
        {
            return std::ranges::any_of(_open,
                                       [](Open const& each) {
                                           return each.end == RestEnd::InText
                                                  && (each.open == "{" || !each.hasBody);
                                       })
                   || (withoutBlanks(line).starts_with('{') && isBehindShellFunction(PartStart::Line));
        }

        /// @return What has no end, once the text is read.
        [[nodiscard]] std::optional<Unclosed> const& unclosed() const noexcept { return _unclosed; }

      private:
        /// A bracket or a construct of another shell without its end.
        struct Open
        {
            std::string_view open;
            std::string_view close;
            std::size_t place = 0;
            /// Whether it is the last word of its line, as in `for x in a; do`. Then its body follows, which
            /// can have empty lines.
            bool hasBody = false;
            RestEnd end = RestEnd::InText; ///< What a text ends in if this is open.
        };

        /// What stands in front of the current place, if a part can start there.
        enum class PartStart : uint8_t
        {
            None,
            Line,
            Semicolon,
            Other,
        };

        /// Looks at what stands in front of a `{`, which starts no value of Endo behind such a head.
        /// @return Whether that is the head of a function of another shell, such as `f ()` or `function f`.
        /// @param start Where the current place is in its line.
        [[nodiscard]] bool isBehindShellFunction(PartStart start) const noexcept
        {
            if (start == PartStart::Line && !_open.empty() && _open.back().open == "function")
                return true;
            auto const front = _text.substr(0, _end);
            auto const head = withoutBlanks(front.substr(front.rfind('\n') + 1));
            if (simpleName(head) == "function")
                return true;
            // `f ()`, where the name can be one that only other shells have, such as `my-f`.
            auto const bracket = std::min(head.find('('), head.size());
            auto const name = withoutBlanksBehind(head.substr(0, bracket));
            auto const behind = head.substr(bracket);
            return !name.empty() && name.find_first_of(Blanks) == std::string_view::npos && !behind.empty()
                   && withoutBlanks(behind.substr(1)) == ")";
        }

        /// Reads one word, sign, string or comment.
        /// @return Whether it ends in the text.
        [[nodiscard]] bool readNext()
        {
            auto const rest = _text.substr(_position);
            if (rest.front() == '\n')
                return endLine();
            if (Blanks.contains(rest.front()))
                return skip(1);
            if (rest.front() == '\\')
                return readEscape(rest);
            if (isLineComment(rest))
                return skip(firstLineOf(rest).size());
            if (rest.starts_with("(*"))
                if (auto const comment = readComment(rest))
                    return *comment;
            auto const length = readToken(rest);
            if (!length)
                return false;
            _position += *length;
            _end = _position;
            return true;
        }

        bool skip(std::size_t length) noexcept
        {
            _position = std::min(_position + length, _text.size());
            return true;
        }

        [[nodiscard]] char before() const noexcept { return _position == 0 ? '\n' : _text[_position - 1]; }

        /// `// a` is an argument of a command.
        [[nodiscard]] bool isLineComment(std::string_view rest) const noexcept
        {
            constexpr auto Ends = std::string_view { " \t\r\n;|&<>()" };
            return Ends.contains(before()) && startsLineComment(rest)
                   && (rest.front() == '#' || _isConstruct || _start == PartStart::Line);
        }

        /// A `\` takes the meaning of the character behind it, or the end of the line. Blanks behind it are
        /// easily overlooked.
        [[nodiscard]] bool readEscape(std::string_view rest) noexcept
        {
            _start = PartStart::None;
            auto const line = firstLineOf(rest);
            if (!withoutBlanks(line.substr(1)).empty())
            {
                skip(2);
                _end = _position;
                return true;
            }
            _isJoined = true;
            skip(line.size());
            return _position < _text.size();
        }

        /// Reads a `(*`. In a command, it is far more often a pattern such as `(*.txt)`.
        /// @return Whether the comment ends in the text; nothing if it is none.
        [[nodiscard]] std::optional<bool> readComment(std::string_view rest)
        {
            auto const length = commentLength(rest);
            auto const isFirst =
                withoutBlanks(_text.substr(0, _position).substr(_text.substr(0, _position).rfind('\n') + 1))
                    .empty();
            if (!isFirst)
            {
                auto const isInLine = length && *length <= firstLineOf(rest).size();
                return isInLine && _isConstruct && !_hasCommand ? std::optional { skip(*length) }
                                                                : std::nullopt;
            }
            if (length)
                return skip(*length);
            noteUnclosed("'(*'", "has no '*)'", _position);
            auto position = firstLineOf(rest).size();
            while (position < rest.size())
            {
                auto const line = firstLineOf(rest.substr(position + 1));
                if (withoutBlanks(line).empty())
                    return skip(position);
                position += 1 + line.size();
            }
            return false;
        }

        /// @param rest A text that starts with `(*`.
        /// @return How long the comment is; nothing if it has no end.
        [[nodiscard]] static std::optional<std::size_t> commentLength(std::string_view rest) noexcept
        {
            auto depth = std::size_t { 0 };
            auto length = std::size_t { 0 };
            do
            {
                auto const inside = rest.substr(length);
                auto const isStart = inside.starts_with("(*");
                auto const isEnd = inside.starts_with("*)");
                if (inside.empty())
                    return std::nullopt;
                if (isStart)
                    ++depth;
                else if (isEnd)
                    --depth;
                length += isStart || isEnd ? 2 : 1;
            } while (depth > 0);
            return length;
        }

        /// Remembers something without an end, unless there was something before.
        void noteUnclosed(std::string what, std::string problem, std::size_t place)
        {
            if (_unclosed)
                return;
            auto const front = _text.substr(0, place);
            _unclosed = Unclosed { .what = std::move(what),
                                   .problem = std::move(problem),
                                   .line = static_cast<uint32_t>(std::ranges::count(front, '\n')) + 1 };
        }

        /// @return true, since a text ends inside of the here-document.
        bool failDocument(Document const& document)
        {
            noteUnclosed(
                "here-document", std::format("has no line '{}' at its end", document.end), document.place);
            return true;
        }

        void noteOpen(Open const& each)
        {
            noteUnclosed(std::format("'{}'", each.open), std::format("has no '{}'", each.close), each.place);
        }

        /// Stops to look for the end of what an empty line ends.
        void forgetOpen()
        {
            if (auto const first = std::ranges::find(_open, false, &Open::hasBody); first != _open.end())
                noteOpen(*first);
            std::erase_if(_open, [](Open const& each) { return !each.hasBody; });
        }

        /// @param behind What follows a word.
        /// @return Whether the line ends there.
        [[nodiscard]] static bool isLineEnd(std::string_view behind) noexcept
        {
            auto const rest = withoutBlanks(firstLineOf(behind));
            return rest.empty() || rest.starts_with('#');
        }

        /// Takes out the last thing that ends like this.
        void close(std::string_view end)
        {
            auto const last = std::ranges::find(_open | std::views::reverse, end, &Open::close);
            if (last != _open.rend())
                _open.erase(std::next(last).base());
        }

        /// Takes out the last bracket that ends like this. If it is the body of a function of another shell,
        /// the function ends with it, and so does all that is open inside. That takes a `}` that is a
        /// command: not one in or behind a word, as in `sed s/}/x/`.
        /// @param rest The text from the bracket on.
        /// @param start What stands in front of it.
        void closeBracket(std::string_view rest, PartStart start)
        {
            constexpr auto Ends = std::string_view { " \t\r\n;|&<>)" };
            auto const end = rest.substr(0, 1);
            auto const last = std::ranges::find(_open | std::views::reverse, end, &Open::close);
            if (last == _open.rend() || last->end != RestEnd::InText)
                return close(end);
            if (start == PartStart::None || (rest.size() > 1 && !Ends.contains(rest[1])))
                return;
            auto body = std::next(last).base();
            if (body != _open.begin() && std::prev(body)->open == "function")
                --body;
            _open.erase(body, _open.end());
        }

        /// @return How long what stands here is; nothing if its end is missing.
        [[nodiscard]] std::optional<std::size_t> readToken(std::string_view rest)
        {
            auto const start = std::exchange(_start, PartStart::None);
            if (rest.starts_with("(("))
                // A calculation, where `<<` is an operator.
                if (auto const end = firstLineOf(rest).find("))"); end != std::string_view::npos)
                    return end + 2;
            if (rest.starts_with("<<<"))
                return 3;
            if (rest.starts_with("<<"))
                return readDocument(rest);
            if (rest.starts_with("&&") || rest.starts_with("||"))
                return startPart(PartStart::Other, 2);
            if (auto const* const pair = findRow(Brackets, rest.substr(0, 1), &BracketPair::open))
            {
                // `f() {`
                auto const isBrace = pair->open == "{";
                auto const hasBody = isBrace && isLineEnd(rest.substr(1));
                _open.push_back({ .open = pair->open,
                                  .close = pair->close,
                                  .place = _position,
                                  .hasBody = hasBody,
                                  .end = isBrace && isBehindShellFunction(start) ? RestEnd::InText
                                         : hasBody                               ? RestEnd::InBody
                                                                                 : RestEnd::InBracket });
                return startPart(PartStart::Other, 1);
            }
            if (findRow(Brackets, rest.substr(0, 1), &BracketPair::close) != nullptr)
            {
                closeBracket(rest, start);
                return 1;
            }
            switch (rest.front())
            {
                case '"':
                case '\'': {
                    auto const length = quotedTokenLength(rest);
                    if (!length)
                        noteUnclosed(std::string { "quote " } + rest.front(), "is not closed", _position);
                    else if (!_textStart && rest.substr(0, *length).contains('\n'))
                        _textStart = _position;
                    return length;
                }
                case ';':
                    if (!isInBracket())
                        _isConstruct = false;
                    return startPart(PartStart::Semicolon, 1);
                case '&': _hasCommand = true; return startPart(PartStart::Other, 1);
                case '|':
                    // An arm.
                    _isConstruct = _isConstruct || start == PartStart::Line;
                    return startPart(PartStart::Other, 1);
                default: break;
            }
            auto const length = std::max(
                std::min({ rest.find_first_of(WordEnds), rest.find_first_of(OtherWordEnds), rest.size() }),
                std::size_t { 1 });
            if (start != PartStart::None)
                readFirstWord(rest, rest.substr(0, length), start);
            return length;
        }

        [[nodiscard]] std::size_t startPart(PartStart start, std::size_t length) noexcept
        {
            _start = start;
            return length;
        }

        [[nodiscard]] bool isInBracket() const noexcept
        {
            return std::ranges::any_of(_open, [](Open const& each) { return each.end != RestEnd::InText; });
        }

        void readFirstWord(std::string_view rest, std::string_view word, PartStart start)
        {
            auto const* const info = findWord(word);
            if ((info != nullptr && info->role != WordRole::Contextual)
                || std::ranges::contains(ContextualStarts, word))
            {
                _isConstruct = true;
                _isType = word == "type";
            }
            if (std::ranges::contains(OpenWords, word))
                _start = PartStart::Other;
            auto const isStart = start == PartStart::Line || start == PartStart::Semicolon;
            if (isStart && std::ranges::contains(WordsWithEnd, word)
                && std::ranges::contains(_open, "function", &Open::open)
                && !std::ranges::contains(_open, "}", &Open::close))
                _open.push_back({ .open = word, .close = "end", .place = _position, .hasBody = true });
            auto const* const row = findRow(ShellWords, word, &ShellWord::word);
            if (row == nullptr)
                return;
            auto const behind = firstLineOf(rest).substr(word.size());
            auto const isAlone = start == PartStart::Line && isLineEnd(behind);
            constexpr auto In = std::string_view { " in" };
            auto const place = behind.find(In);
            auto const isIn = row->role == BlockWordRole::OpensWithIn && place != std::string_view::npos;
            auto const isFunction = row->role == BlockWordRole::OpensWithName && isStart && !isLineEnd(behind)
                                    && !behind.contains('{');
            auto const isOpened = (row->role == BlockWordRole::Opens && isStart)
                                  || (row->role == BlockWordRole::OpensAlone && isAlone) || isIn
                                  || isFunction;
            if (isOpened)
                _open.push_back(
                    { .open = row->word,
                      .close = row->close,
                      .place = _position,
                      .hasBody = isFunction || isLineEnd(isIn ? behind.substr(place + In.size()) : behind) });
            else if (row->role == BlockWordRole::Closes)
                close(row->close);
        }

        /// @param rest A text that starts with a quote.
        /// @return The length up to the quote that closes it; nothing if there is none.
        [[nodiscard]] std::optional<std::size_t> quotedTokenLength(std::string_view rest) const
        {
            constexpr auto Quotes = std::size_t { 2 };
            if (rest.starts_with('\''))
                return singleQuotedLength(rest);
            if (before() == '$')
                return holedLength(rest);
            return quotedLength(rest.substr(1)).transform([](auto inside) { return inside + Quotes; });
        }

        /// Reads a `$"…{x}…"` behind its `$`. A quote in a hole starts a string of its own.
        /// @return Its length; nothing if it is not closed.
        [[nodiscard]] static std::optional<std::size_t> holedLength(std::string_view rest)
        {
            auto depth = std::size_t { 0 };
            auto length = std::size_t { 1 };
            while (length < rest.size())
            {
                auto const inside = rest.substr(length);
                auto step = std::size_t { 1 };
                if (inside.front() == '\\' || (depth == 0 && inside.starts_with("{{")))
                    step = 2;
                else if (inside.front() == '"' && depth == 0)
                    return length + 1;
                else if (inside.front() == '"')
                {
                    auto const string = quotedLength(inside.substr(1));
                    if (!string)
                        return std::nullopt;
                    step = *string + 2;
                }
                else if (inside.front() == '{')
                    ++depth;
                else if (inside.front() == '}' && depth > 0)
                    --depth;
                length += step;
            }
            return std::nullopt;
        }

        /// `'…'`, but not the `'a` of a type or the end of a name such as `x'`.
        [[nodiscard]] std::optional<std::size_t> singleQuotedLength(std::string_view rest) const
        {
            if (_isConstruct && !_hasCommand)
            {
                // In `echo it's`, it is a quote all the same.
                if (isNameByte(before()) && (rest.size() == 1 || !isNameByte(rest[1])))
                    return 1;
                auto const name = simpleName(rest.substr(1));
                auto const front = _text.substr(0, _end);
                auto const isBehindType =
                    _isType || (!front.empty() && std::string_view { ":<>*,(" }.contains(front.back()));
                if (isBehindType && !name.empty() && !rest.substr(1 + name.size()).starts_with('\''))
                    return 1 + name.size();
            }
            // Only in `$'…'` a `\` means something.
            auto const hasEscapes = before() == '$';
            auto length = std::size_t { 1 };
            while (length < rest.size() && rest[length] != '\'')
                length += hasEscapes && rest[length] == '\\' ? 2 : 1;
            return length < rest.size() ? std::optional { length + 1 } : std::nullopt;
        }

        /// Reads `<<END`, `<<'END'` or `<<-END`. The lines come behind the current one.
        [[nodiscard]] std::size_t readDocument(std::string_view rest)
        {
            constexpr auto Ends = std::string_view { " \t\r\n;|&<>()" };
            auto document =
                Document { .end = {}, .place = _position, .isTabbed = rest.substr(2).starts_with('-') };
            auto const operatorLength = std::size_t { document.isTabbed ? 3U : 2U };
            auto const line = firstLineOf(rest);
            auto length = line.size() - withoutBlanks(line.substr(operatorLength)).size();
            auto const start = length;
            // `1 << 2`
            if (length < line.size() && isDigit(line[length]))
                return operatorLength;
            while (length < line.size() && !Ends.contains(line[length]))
            {
                auto const character = line[length++];
                auto const isQuote = character == '"' || character == '\'';
                if (!isQuote && character != '\\')
                {
                    document.end += character;
                    continue;
                }
                document.isLiteral = true;
                auto const inside = line.substr(length);
                auto const size = isQuote ? std::min(inside.find(character), inside.size())
                                          : std::min(inside.size(), std::size_t { 1 });
                document.end += inside.substr(0, size);
                length = std::min(length + size + (isQuote ? 1 : 0), line.size());
            }
            if (length == start)
                return operatorLength;
            _documents.push_back(std::move(document));
            return length;
        }

        /// Goes to the next line that is no text of a here-document.
        [[nodiscard]] bool endLine()
        {
            ++_position;
            if (std::exchange(_isJoined, false))
                return true;
            _start = PartStart::Line;
            if (!_documents.empty() && !_textStart)
                _textStart = _position;
            for (auto const& document: std::exchange(_documents, {}))
                if (!skipDocument(document))
                    return !failDocument(document);
            // Behind the last line of a here-document, there can be no line at all.
            auto const hasLine = _position <= _text.size();
            _position = std::min(_position, _text.size());
            if (hasLine && withoutBlanks(firstLineOf(_text.substr(_position))).empty())
            {
                forgetOpen();
                _isHeldBack = false;
            }
            else if (!startsWithBlank(_text.substr(_position)))
                _isHeldBack = _isHeldBack || isBehindOpenLine();
            if (!isInBracket() && !startsWithBlank(_text.substr(_position)))
            {
                _isConstruct = false;
                _isType = false;
                _hasCommand = false;
            }
            return true;
        }

        [[nodiscard]] bool skipDocument(Document const& document) noexcept
        {
            auto isJoined = false;
            while (_position <= _text.size())
            {
                auto line = firstLineOf(_text.substr(_position));
                _position += line.size() + 1;
                if (line.ends_with('\r'))
                    line.remove_suffix(1);
                if (document.isTabbed)
                    line.remove_prefix(std::min(line.find_first_not_of('\t'), line.size()));
                if (!isJoined && line == document.end)
                    return true;
                isJoined = !document.isLiteral && isJoinedBelow(line);
            }
            return false;
        }

        /// @return Whether the current line, which has not been read yet, does not belong to what is refused
        ///         above it. An open bracket or operator takes no definition along.
        [[nodiscard]] bool isBehindRefused() const;

        /// @return Whether the line that has just ended takes commands along that are not indented: nobody
        ///         knows how many.
        [[nodiscard]] bool isBehindOpenLine() const
        {
            constexpr auto Finally = std::string_view { "finally" };
            auto const text = _text.substr(0, _end);
            auto const line = withoutBlanks(text.substr(text.rfind('\n') + 1));
            return line == Finally || std::ranges::any_of(OpenOperators, [&](auto const each) {
                       return line.ends_with(each);
                   });
        }

        [[nodiscard]] bool isBehindOperator() const
        {
            auto const text = _text.substr(0, _end);
            auto const isAtEnd = [&](std::string_view each) {
                return text.ends_with(each);
            };
            auto const isLastWord = [&](std::string_view word) {
                return isAtEnd(word)
                       && (text.size() == word.size() || !isNameByte(text[text.size() - word.size() - 1]));
            };
            return std::ranges::any_of(OpenOperators, isAtEnd)
                   || (_isConstruct
                       && (std::ranges::any_of(OpenInConstructs, isAtEnd)
                           || std::ranges::any_of(OpenWords, isLastWord)));
        }

        std::string_view _text;
        std::size_t _position = 0; ///< What is read next.
        std::size_t _end = 0;      ///< Where the last thing ends that is no blank and no comment.
        PartStart _start = PartStart::Line;
        bool _isConstruct = false; ///< Whether the part starts with a word such as `let`.
        bool _isType = false;      ///< Whether that is `type`.
        bool _hasCommand = false;  ///< Whether a `&` stood in the part.
        bool _isJoined = false;    ///< Whether a `\` ends the current line.
        bool _isHeldBack = false;  ///< See isBehindOpenLine(). An empty line ends it.
        std::vector<Open> _open;   ///< What needs an end, the first one first.
        std::optional<Unclosed> _unclosed;
        std::optional<std::size_t> _textStart; ///< Where the first text of several lines starts.
        std::vector<Document> _documents;      ///< Those of the current line.
    };

    // }}}
    // {{{ What a text defines

    /// The words that can stand between `let` and the name.
    constexpr auto LetModifiers = std::to_array<std::string_view>(
        { "export", "global", "manual", "mut", "mutable", "passthrough", "private", "rec", "use" });

    /// Takes a word and the blanks behind it from the start of a text.
    /// @return Whether it stood there.
    bool takeWord(std::string_view& text, std::string_view word) noexcept
    {
        if (!text.starts_with(word) || !startsWithBlank(text.substr(word.size())))
            return false;
        text = withoutBlanks(text.substr(word.size()));
        return true;
    }

    /// @param pattern What stands between `let` and `=`.
    /// @return The name of a function or value, or those in a pattern such as `(a, b)`.
    [[nodiscard]] std::vector<std::string> namesInPattern(std::string_view pattern)
    {
        auto const first = simpleName(pattern);
        if (!first.empty() && !withoutBlanks(pattern.substr(first.size())).starts_with(','))
            return { std::string { first } };
        auto names = std::vector<std::string> {};
        while (!pattern.empty())
        {
            auto const name = simpleName(pattern);
            if (!name.empty() && name != "_" && !isCapitalized(name))
                names.emplace_back(name);
            pattern.remove_prefix(std::max(name.size(), std::size_t { 1 }));
        }
        return names;
    }

    /// @param part The text of a part, without blanks at its start.
    [[nodiscard]] std::vector<std::string> namesDefinedBy(std::string_view part)
    {
        std::ignore = takeWord(part, "private");
        for (auto const word: { std::string_view { "type" }, std::string_view { "module" } })
            if (takeWord(part, word))
            {
                // `type git` and `module load gcc` are commands.
                auto const name = simpleName(part);
                auto const behind = withoutBlanks(part.substr(name.size()));
                auto const isDefinition =
                    !name.empty() && !behind.empty() && std::string_view { "=<'" }.contains(behind.front());
                return isDefinition ? std::vector { std::string { name } } : std::vector<std::string> {};
            }
        // `import screenshot.png` is a command.
        if (takeWord(part, "import"))
            return isCapitalized(part) ? std::vector { std::string { simpleName(part) } }
                                       : std::vector<std::string> {};
        auto const isSecond = takeWord(part, "and");
        if (!isSecond && !takeWord(part, "let"))
            return {};
        auto isRecursive = isSecond;
        while (auto const* const word =
                   findRowIf(LetModifiers, [&](std::string_view each) { return takeWord(part, each); }))
            isRecursive = isRecursive || *word == "rec";
        part = part.substr(0, part.find(';'));
        auto names = namesInPattern(part.substr(0, part.find('=')));
        constexpr auto Next = std::string_view { " and " };
        for (auto next = part.find(Next); isRecursive && next != std::string_view::npos;
             next = part.find(Next))
        {
            part = withoutBlanks(part.substr(next + Next.size()));
            if (auto const name = simpleName(part); !name.empty())
                names.emplace_back(name);
        }
        return names;
    }

    // }}}

    bool RestReader::isBehindRefused() const
    {
        auto const isText = std::ranges::contains(_open, RestEnd::InText, &Open::end);
        auto const line = withoutBlanks(firstLineOf(_text.substr(_position)));
        return (_open.empty() && !_isHeldBack)
               || (!isText && (line.empty() || !namesDefinedBy(line).empty()));
    }
} // namespace

bool isOpenAtEnd(std::string_view source)
{
    return endOfRest(source) != RestEnd::Closed;
}

RestEnd endOfRest(std::string_view source)
{
    return RestReader { source }.read();
}

bool isInShellBlock(std::string_view source, std::string_view line)
{
    auto reader = RestReader { source };
    std::ignore = reader.read();
    return reader.isInShellBlock(line);
}

std::optional<TextPart> refusedTextIn(std::string_view source)
{
    return RestReader { source }.readRefusedText();
}

std::optional<Unclosed> unclosedIn(std::string_view source)
{
    auto reader = RestReader { source };
    std::ignore = reader.read();
    return reader.unclosed();
}

std::vector<std::vector<std::string>> definitionsIn(std::string_view source)
{
    auto const indentation = widthOfIndentation(source);
    auto definitions = std::vector<std::vector<std::string>> { namesDefinedBy(withoutBlanks(source)) };
    // Brackets do not count: one that is not closed can be the mistake.
    auto position = std::size_t { 0 };
    while (position < source.size())
    {
        auto const rest = source.substr(position);
        if (rest.front() == '"' || rest.front() == '\'')
        {
            // One that is not closed can be an apostrophe.
            auto const isClosed = rest.front() == '"' ? quotedLength(rest.substr(1)).has_value()
                                                      : rest.find('\'', 1) != std::string_view::npos;
            position += isClosed ? stringLength(rest) : 1;
            continue;
        }
        auto const isTwo = rest.starts_with("&&") || rest.starts_with("||");
        position += isTwo ? 2 : 1;
        auto const next = source.substr(position);
        if (!isTwo && rest.front() != ';'
            && (rest.front() != '\n' || widthOfIndentation(firstLineOf(next)) > indentation))
            continue;
        if (auto names = namesDefinedBy(withoutBlanks(next)); !names.empty())
            definitions.push_back(std::move(names));
    }
    return definitions;
}

} // namespace endo::frontend::syntax
