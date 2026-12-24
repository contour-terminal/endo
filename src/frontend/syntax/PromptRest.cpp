// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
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

    /// The brackets that open, and those that close them at the same places.
    constexpr auto OpenBrackets = std::string_view { "([{" };
    constexpr auto CloseBrackets = std::string_view { ")]}" };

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

    /// The constructs that end with a word of their own; all but `try` are those of other shells.
    enum class ShellBlock : uint8_t
    {
        Branch,
        Loop,
        Case,
        Attempt,
        Function,
        Count,
    };

    /// What a word does to a construct of another shell.
    enum class BlockWordRole : uint8_t
    {
        Opens,         ///< Behind a `;` or alone on its line. Of these, Endo only has `try`.
        OpensWithIn,   ///< At the start of a part, if ` in` follows.
        OpensWithName, ///< At the start of a line or behind a `;`, if a name follows and no `{`.
        Closes,        ///< At the start of a part.
    };

    struct ShellWord
    {
        std::string_view word;
        ShellBlock block {};
        BlockWordRole role {};
    };

    constexpr auto ShellWords = std::to_array<ShellWord>({
        { .word = "then", .block = ShellBlock::Branch, .role = BlockWordRole::Opens },
        // Another `then` follows, but no other `fi`.
        { .word = "elif", .block = ShellBlock::Branch, .role = BlockWordRole::Closes },
        { .word = "fi", .block = ShellBlock::Branch, .role = BlockWordRole::Closes },
        { .word = "do", .block = ShellBlock::Loop, .role = BlockWordRole::Opens },
        { .word = "done", .block = ShellBlock::Loop, .role = BlockWordRole::Closes },
        { .word = "case", .block = ShellBlock::Case, .role = BlockWordRole::OpensWithIn },
        { .word = "esac", .block = ShellBlock::Case, .role = BlockWordRole::Closes },
        { .word = "try", .block = ShellBlock::Attempt, .role = BlockWordRole::Opens },
        { .word = "with", .block = ShellBlock::Attempt, .role = BlockWordRole::Closes },
        { .word = "finally", .block = ShellBlock::Attempt, .role = BlockWordRole::Closes },
        { .word = "function", .block = ShellBlock::Function, .role = BlockWordRole::OpensWithName },
        { .word = "end", .block = ShellBlock::Function, .role = BlockWordRole::Closes },
    });

    /// The words that have an `end` in fish, besides `function`. Elsewhere they mean something else, so they
    /// count only in such a function.
    constexpr auto WordsWithEnd =
        std::to_array<std::string_view>({ "begin", "for", "if", "switch", "while" });

    /// A here-document whose lines follow.
    struct Document
    {
        std::string end;        ///< The line that ends it.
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

        [[nodiscard]] bool isOpenAtEnd()
        {
            while (_position < _text.size())
                if (!readNext())
                    return true;
            constexpr auto IsOpen = [](std::size_t count) {
                return count > 0;
            };
            return !_documents.empty() || std::ranges::any_of(_brackets, IsOpen)
                   || std::ranges::any_of(_blocks, IsOpen) || isBehindOperator();
        }

      private:
        /// What stands in front of the current place, if a part can start there.
        enum class PartStart : uint8_t
        {
            None,
            Line,
            Semicolon,
            Other,
        };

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
                return skipComment(rest);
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

        [[nodiscard]] bool skipComment(std::string_view rest) noexcept
        {
            auto depth = std::size_t { 0 };
            auto length = std::size_t { 0 };
            do
            {
                auto const inside = rest.substr(length);
                auto const isStart = inside.starts_with("(*");
                auto const isEnd = inside.starts_with("*)");
                if (inside.empty())
                    return false;
                if (isStart)
                    ++depth;
                else if (isEnd)
                    --depth;
                length += isStart || isEnd ? 2 : 1;
            } while (depth > 0);
            return skip(length);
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
            if (auto const bracket = OpenBrackets.find(rest.front()); bracket != std::string_view::npos)
            {
                ++_brackets[bracket];
                return startPart(PartStart::Other, 1);
            }
            if (auto const bracket = CloseBrackets.find(rest.front()); bracket != std::string_view::npos)
            {
                // The `{` can stand below the name of the function.
                if (rest.front() == '}' && _brackets[bracket] == 1)
                    _blocks[std::to_underlying(ShellBlock::Function)] = 0;
                _brackets[bracket] -= std::min(_brackets[bracket], std::size_t { 1 });
                return 1;
            }
            switch (rest.front())
            {
                case '"': {
                    constexpr auto Quotes = std::size_t { 2 };
                    return quotedLength(rest.substr(1)).transform([](auto inside) {
                        return inside + Quotes;
                    });
                }
                case '\'': return singleQuotedLength(rest);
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
            return std::ranges::any_of(_brackets, [](std::size_t count) { return count > 0; });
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
            if (auto& functions = _blocks[std::to_underlying(ShellBlock::Function)];
                functions > 0 && isStart && std::ranges::contains(WordsWithEnd, word))
                ++functions;
            auto const* const row = findRow(ShellWords, word, &ShellWord::word);
            if (row == nullptr)
                return;
            auto& count = _blocks[std::to_underlying(row->block)];
            auto const behind = firstLineOf(rest).substr(word.size());
            auto const isAlone = start == PartStart::Line && withoutBlanks(behind).empty();
            switch (row->role)
            {
                case BlockWordRole::Opens: count += start == PartStart::Semicolon || isAlone ? 1 : 0; break;
                case BlockWordRole::OpensWithIn: count += behind.contains(" in") ? 1 : 0; break;
                case BlockWordRole::OpensWithName:
                    count += isStart && !withoutBlanks(behind).empty() && !behind.contains('{') ? 1 : 0;
                    break;
                case BlockWordRole::Closes: count -= std::min(count, std::size_t { 1 }); break;
            }
        }

        /// `'…'`, but not the `'a` of a type or the end of a name such as `x'`.
        [[nodiscard]] std::optional<std::size_t> singleQuotedLength(std::string_view rest) const
        {
            if (_isConstruct && !_hasCommand)
            {
                if (isNameByte(before()))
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
            auto document = Document { .end = {}, .isTabbed = rest.substr(2).starts_with('-') };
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
            for (auto const& document: std::exchange(_documents, {}))
                if (!skipDocument(document))
                    return false;
            _position = std::min(_position, _text.size());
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
        std::array<std::size_t, OpenBrackets.size()> _brackets {}; ///< How many of each are open.
        std::array<std::size_t, std::to_underlying(ShellBlock::Count)> _blocks {}; ///< The same.
        std::vector<Document> _documents; ///< Those of the current line.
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
} // namespace

bool isOpenAtEnd(std::string_view source)
{
    return RestReader { source }.isOpenAtEnd();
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
