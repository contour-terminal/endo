// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <limits>
#include <ranges>
#include <string>
#include <utility>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/CommandWord.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend::syntax
{

namespace
{
    constexpr auto NoPosition = std::numeric_limits<std::size_t>::max();

    /// Stands for a `\` and for the character whose meaning it takes away. No word can have it.
    constexpr auto Masked = '\x01';

    /// @return A word with a Masked in place of each byte of an escape or of a `\` at the end of a line, so
    ///         that nothing in it is special that has lost its meaning.
    [[nodiscard]] std::string maskEscapes(std::string_view text, WordPosition position, Dialect dialect)
    {
        auto result = std::string { text };
        if (!hasEscapes(text, position, dialect))
            return result;
        auto index = text.find('\\');
        while (index != std::string_view::npos)
        {
            auto const rest = text.substr(index);
            auto const isEscape = rest.starts_with(LineContinuation) || startsEscape(rest);
            if (isEscape)
                result.replace(index, EscapeLength, EscapeLength, Masked);
            index = text.find('\\', index + (isEscape ? EscapeLength : 1));
        }
        return result;
    }

    /// @return Whether a word starts with a path from a drive, such as `C:\Users`.
    [[nodiscard]] constexpr bool isDrivePath(std::string_view text) noexcept
    {
        return text.size() > 2 && isLetter(text.front()) && text.substr(1).starts_with(R"(:\)");
    }

    /// @return Whether a text can be the name of a user behind a `~`. A number there has another meaning in
    ///         a shell.
    [[nodiscard]] constexpr bool isUserName(std::string_view text) noexcept
    {
        return !text.empty() && (isLetter(text.front()) || text.front() == '_')
               && std::ranges::all_of(text, [](char character) {
                      return isLetter(character) || isDigit(character)
                             || std::string_view { "_-." }.contains(character);
                  });
    }

    /// Whether a shell finds the same pairs of brackets in a word.
    enum class BracketReading : uint8_t
    {
        Clear,
        Ambiguous, ///< It does not: braces come first in a shell, and a `[` in brackets is text.
    };

    /// The pairs of brackets in a word that have a meaning: `[…]` that is not empty, and `{…}` with a comma
    /// or two dots in it and not in other braces.
    struct Brackets
    {
        /// For each character of the word the position of the bracket that closes such a pair, or NoPosition.
        /// Empty if there are no brackets.
        std::vector<std::size_t> closers;
        BracketReading reading = BracketReading::Clear;
    };

    /// @return Whether what stands between `[` and `]` is the name of a class, as in `[[:alpha:]]`.
    [[nodiscard]] constexpr bool isCharacterClass(std::string_view inside) noexcept
    {
        return inside.size() > 2 && inside.starts_with(':') && inside.ends_with(':');
    }

    /// @param text A word.
    [[nodiscard]] Brackets bracketsOf(std::string_view text)
    {
        struct OpenBrace
        {
            std::size_t position;
            bool hasAlternatives;
        };

        auto result = Brackets {};
        if (text.find_first_of("[{") == std::string_view::npos)
            return result;
        result.closers.assign(text.size(), NoPosition);
        auto braces = std::vector<OpenBrace> {};
        auto brackets = std::vector<std::size_t> {};
        auto lastBrace = std::size_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, text.size()))
        {
            auto const rest = text.substr(index);
            if (rest.front() == '{' || rest.front() == '}')
                lastBrace = index;
            if (rest.front() == '{')
            {
                braces.push_back({ .position = index, .hasAlternatives = false });
            }
            else if (rest.front() == '[')
            {
                brackets.push_back(index);
            }
            else if (rest.front() == '}' && !braces.empty())
            {
                if (braces.back().hasAlternatives)
                    result.closers[braces.back().position] = index;
                braces.pop_back();
            }
            else if (rest.front() == ']' && !brackets.empty() && !isFirstInSet(text, index))
            {
                auto const start = brackets.back();
                auto const inside = text.substr(start + 1, index - start - 1);
                brackets.pop_back();
                if (!inside.empty() && inside != "!" && inside != "^")
                    result.closers[start] = index;
                if (lastBrace > start || (!brackets.empty() && !isCharacterClass(inside)))
                    result.reading = BracketReading::Ambiguous;
            }
            else if ((rest.front() == ',' || rest.starts_with("..")) && !braces.empty())
            {
                braces.back().hasAlternatives = true;
            }
        }
        return result;
    }

    /// @return Whether a `\` stands in a word where it does not separate folders.
    [[nodiscard]] bool hasBackslash(std::string_view text, WordPosition position) noexcept
    {
        return text.contains('\\') && !(position == WordPosition::Start && isWindowsPath(text));
    }

    /// @return Whether a `\` stands in a pattern in brackets or in braces with alternatives. What they
    /// consist
    ///         of is kept as it is written.
    [[nodiscard]] bool hasEscapeInBrackets(std::string_view text, WordPosition /*position*/)
    {
        auto const closers = bracketsOf(text).closers;
        return std::ranges::any_of(std::views::iota(std::size_t { 0 }, closers.size()), [&](auto start) {
            return closers[start] != NoPosition
                   && text.substr(start, closers[start] - start).contains(Masked);
        });
    }

    [[nodiscard]] bool isAmbiguous(std::string_view text, WordPosition /*position*/)
    {
        return bracketsOf(text).reading == BracketReading::Ambiguous;
    }

    /// @return Whether a `~` at the start of a word is neither alone nor followed by a slash or a user. In
    ///         shells, `~+`, `~-` and `~1` are other directories, and `~{a,b}` are two homes.
    [[nodiscard]] bool hasOddHome(std::string_view text, WordPosition position) noexcept
    {
        if (position != WordPosition::Start || !text.starts_with('~'))
            return false;
        auto const user = text.substr(1, text.find('/') - 1);
        return !user.empty() && !isUserName(user);
    }

    /// @return Whether a shell would replace a `~` further back in a word: in the alternatives of braces, and
    ///         in the value of `NAME=~/x:~/y`.
    [[nodiscard]] bool hasInnerHome(std::string_view text, WordPosition position) noexcept
    {
        if (text.contains("{~") || (text.contains(",~") && text.contains('{')))
            return true;
        // The name can stand in front of the string.
        if (position == WordPosition::BehindString)
            return text.contains(":~");
        auto const equal = text.find('=');
        if (equal == std::string_view::npos)
            return false;
        auto name = text.substr(0, equal);
        if (name.ends_with('+'))
            name.remove_suffix(1);
        auto const value = text.substr(equal + 1);
        return isVariableName(name) && (value.starts_with('~') || value.contains(":~"));
    }

    /// How a mistake in a word is found.
    struct MistakeRule
    {
        /// Whether a word has it. It gets the word of maskEscapes().
        bool (*isIn)(std::string_view text, WordPosition position) = nullptr;
        WordMistake mistake;               ///< What to say.
        std::optional<Dialect> dialect {}; ///< Where it is one; everywhere if there is none.
    };

    constexpr auto MistakeRules = std::array {
        MistakeRule { .isIn = hasBackslash,
                      .mistake = { .kind = WordMistakeKind::Backslash,
                                   .message = "a '\\' does not change what follows it in a command",
                                   .hint = "put the whole argument in single quotes, as in 'my file'; in a "
                                           "path, '/' works on every system" },
                      .dialect = Dialect::File },
        MistakeRule {
            .isIn = hasBackslash,
            .mistake = { .kind = WordMistakeKind::Escape,
                         .message = "a '\\' in front of a letter or digit has no meaning in a command",
                         .hint = "leave it out, or put it in single quotes together with the letter if it "
                                 "is a part of the word; in a path, '/' works on every system" },
            .dialect = Dialect::Prompt },
        MistakeRule { .isIn = hasEscapeInBrackets,
                      .mistake = { .kind = WordMistakeKind::Other,
                                   .message = "a '\\' cannot stand in '[…]' or '{…}'",
                                   .hint = "write the arguments one by one, or put the word in quotes if the "
                                           "brackets are a part of it" } },
        MistakeRule { .isIn = isAmbiguous,
                      .mistake = { .kind = WordMistakeKind::Other,
                                   .message = "'[…]' in a command cannot have other brackets or braces in it",
                                   .hint = "put the word in quotes, or write the arguments one by one" } },
        MistakeRule { .isIn = hasOddHome,
                      .mistake = { .kind = WordMistakeKind::Other,
                                   .message = "'~' only stands for a home directory in '~/…' and '~user/…'",
                                   .hint = "put the word in quotes if the '~' is a part of it" } },
        MistakeRule {
            .isIn = hasInnerHome,
            .mistake = { .kind = WordMistakeKind::Other,
                         .message = "'~' only stands for the home directory at the start of a word",
                         .hint = "write the directory itself, or put the word in quotes if the '~' is a "
                                 "part of it" } },
    };

    /// Divides a bare word into its parts.
    class BareWord
    {
      public:
        /// @param text The word.
        /// @param masked The same from maskEscapes().
        /// @param range Where it stands.
        BareWord(std::string_view text, std::string_view masked, SourceRange range):
            _text { text }, _masked { masked }, _closers { bracketsOf(masked).closers }, _place { range }
        {
        }

        /// @param position Where the word stands in the argument.
        /// @return The parts.
        [[nodiscard]] std::vector<WordPart> split(WordPosition position) &&
        {
            if (position == WordPosition::Start && _text.starts_with('~'))
                splitHome();
            while (_position < _text.size())
            {
                auto const [kind, length] = specialPartHere();
                if (kind == WordPartKind::Text)
                {
                    _position += length;
                    continue;
                }
                add(WordPartKind::Text, _position);
                if (_text.substr(_position).starts_with(LineContinuation))
                    skipLineEnd();
                else
                    add(kind, _position + length);
                _position = _start;
            }
            add(WordPartKind::Text, _text.size());
            return std::move(_parts);
        }

      private:
        /// A part that starts somewhere.
        struct Found
        {
            WordPartKind kind;
            std::size_t length;
        };

        /// `~` or `~user`, up to the first slash.
        void splitHome()
        {
            auto const end = std::min(_masked.find('/'), _masked.size());
            if (end > 1 && !isUserName(_masked.substr(1, end - 1)))
                return;
            add(WordPartKind::Home, end);
            _parts.back().text.erase(0, 1);
            _position = end;
        }

        [[nodiscard]] Found specialPartHere() const noexcept
        {
            auto const character = _masked[_position];
            if (character == Masked)
                return { .kind = WordPartKind::Quoted, .length = EscapeLength };
            if (character == '*')
                return { .kind = WordPartKind::Glob,
                         .length = std::min(_masked.find_first_not_of('*', _position), _masked.size())
                                   - _position };
            if (character == '?')
                return { .kind = WordPartKind::Glob, .length = 1 };
            auto const closer = _closers.empty() ? NoPosition : _closers[_position];
            if (closer == NoPosition)
                return { .kind = WordPartKind::Text, .length = 1 };
            return { .kind = character == '[' ? WordPartKind::Glob : WordPartKind::Braces,
                     .length = closer + 1 - _position };
        }

        /// Leaves out a `\` at the end of a line, which is next.
        void skipLineEnd() noexcept
        {
            ++_place.line;
            _place.column = 1;
            _start += LineContinuation.size();
        }

        /// Adds the text from the end of the last part on, unless it is empty.
        /// @param kind What it is.
        /// @param end Where it ends.
        void add(WordPartKind kind, std::size_t end)
        {
            if (end <= _start)
                return;
            auto const text = _text.substr(_start, end - _start);
            auto const isInside = [](char character) {
                return (static_cast<unsigned char>(character) & 0b1100'0000U) == 0b1000'0000U;
            };
            _place.endLine = _place.line;
            _place.endColumn =
                _place.column
                + static_cast<uint32_t>(text.size()
                                        - static_cast<std::size_t>(std::ranges::count_if(text, isInside)));
            auto const canMatch =
                kind == WordPartKind::Glob
                || (kind == WordPartKind::Braces && text.find_first_of("*?[") != std::string_view::npos);
            _parts.push_back({ .kind = kind,
                               .range = _place,
                               .text = std::string { text.substr(kind == WordPartKind::Quoted ? 1 : 0) },
                               .value = nullptr,
                               .matching = canMatch ? FileMatching::Possible : FileMatching::None });
            _place.column = _place.endColumn;
            _start = end;
        }

        std::string_view _text;
        std::string_view _masked; ///< The text without what has lost its meaning.
        std::vector<std::size_t> _closers;
        SourceRange _place; ///< The place of the last part; its column is where the next one starts.
        std::vector<WordPart> _parts;
        std::size_t _start = 0;    ///< The end of the last part.
        std::size_t _position = 0; ///< What has been looked at.
    };
} // namespace

bool isWindowsPath(std::string_view text) noexcept
{
    if (text.starts_with(R"(\\)"))
        return text.size() > 2 && (isLetter(text[2]) || isDigit(text[2]));
    return isDrivePath(text);
}

bool startsEscape(std::string_view text) noexcept
{
    if (text.size() < EscapeLength || text.front() != '\\')
        return false;
    auto const character = text[1];
    auto const isPrintable = character >= ' ' && character <= '~';
    return character == '\t' || (isPrintable && !isLetter(character) && !isDigit(character));
}

bool isDriveValue(std::string_view word) noexcept
{
    auto const equal = word.find('=');
    return equal != std::string_view::npos && isVariableName(word.substr(0, equal))
           && isWindowsPath(word.substr(equal + 1));
}

bool hasEscapes(std::string_view text, WordPosition position, Dialect dialect) noexcept
{
    return dialect == Dialect::Prompt && !(position == WordPosition::Start && isDrivePath(text));
}

bool isVariableName(std::string_view text) noexcept
{
    return !text.empty() && !isDigit(text.front()) && std::ranges::all_of(text, [](char character) {
        return isDigit(character) || isLetter(character) || character == '_';
    });
}

bool isFirstInSet(std::string_view text, std::size_t index) noexcept
{
    constexpr auto Starts = std::array<std::string_view, 3> { "[", "[!", "[^" };
    auto const before = text.substr(0, index);
    if (std::ranges::none_of(Starts, [&](std::string_view start) { return before.ends_with(start); }))
        return false;
    // What ends a word or a part of a path.
    auto const end = text.find_first_of("]/ \t\n|<>()'\"`;&$", index + 1);
    return end != std::string_view::npos && text[end] == ']';
}

bool endsWithBracketSet(std::string_view text) noexcept
{
    return text.ends_with("]]") && isFirstInSet(text, text.size() - 2);
}

std::optional<WordMistake> findWordMistake(std::string_view text, WordPosition position, Dialect dialect)
{
    auto const masked = maskEscapes(text, position, dialect);
    auto const* const rule = findRowIf(MistakeRules, [&](MistakeRule const& row) {
        return row.dialect.value_or(dialect) == dialect && row.isIn(masked, position);
    });
    return rule != nullptr ? std::optional { rule->mistake } : std::nullopt;
}

std::vector<WordPart> splitWord(std::string_view text,
                                SourceRange range,
                                WordPosition position,
                                Dialect dialect)
{
    auto const masked = maskEscapes(text, position, dialect);
    return BareWord { text, masked, range }.split(position);
}

} // namespace endo::frontend::syntax
