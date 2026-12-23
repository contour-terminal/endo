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

    /// @return Whether a word is a path of Windows from its root, in which a backslash can only be a
    ///         separator.
    [[nodiscard]] constexpr bool isWindowsPath(std::string_view text) noexcept
    {
        if (text.starts_with(R"(\\)"))
            return text.size() > 2 && (isLetter(text[2]) || isDigit(text[2]));
        return text.size() > 2 && isLetter(text.front()) && text.substr(1).starts_with(R"(:\)");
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
            else if (rest.front() == ']' && !brackets.empty())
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
        bool (*isIn)(std::string_view text, WordPosition position) = nullptr; ///< Whether a word has it.
        WordMistake mistake;                                                  ///< What to say.
    };

    constexpr auto MistakeRules = std::array {
        MistakeRule { .isIn = hasBackslash,
                      .mistake = { .message = "a '\\' does not change what follows it in a command",
                                   .hint = "put the whole argument in single quotes, as in 'my file'; in a "
                                           "path, '/' works on every system" } },
        MistakeRule { .isIn = isAmbiguous,
                      .mistake = { .message = "'[…]' in a command cannot have other brackets or braces in it",
                                   .hint = "put the word in quotes, or write the arguments one by one" } },
        MistakeRule { .isIn = hasOddHome,
                      .mistake = { .message = "'~' only stands for a home directory in '~/…' and '~user/…'",
                                   .hint = "put the word in quotes if the '~' is a part of it" } },
        MistakeRule {
            .isIn = hasInnerHome,
            .mistake = { .message = "'~' only stands for the home directory at the start of a word",
                         .hint = "write the directory itself, or put the word in quotes if the '~' is a "
                                 "part of it" } },
    };

    /// Divides a bare word into its parts.
    class BareWord
    {
      public:
        /// @param text The word.
        /// @param range Where it stands.
        BareWord(std::string_view text, SourceRange range):
            _text { text }, _closers { bracketsOf(text).closers }, _place { range }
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
            auto const end = std::min(_text.find('/'), _text.size());
            if (end > 1 && !isUserName(_text.substr(1, end - 1)))
                return;
            add(WordPartKind::Home, end);
            _parts.back().text.erase(0, 1);
            _position = end;
        }

        [[nodiscard]] Found specialPartHere() const noexcept
        {
            auto const character = _text[_position];
            if (character == '*')
                return { .kind = WordPartKind::Glob,
                         .length =
                             std::min(_text.find_first_not_of('*', _position), _text.size()) - _position };
            if (character == '?')
                return { .kind = WordPartKind::Glob, .length = 1 };
            auto const closer = _closers.empty() ? NoPosition : _closers[_position];
            if (closer == NoPosition)
                return { .kind = WordPartKind::Text, .length = 1 };
            return { .kind = character == '[' ? WordPartKind::Glob : WordPartKind::Braces,
                     .length = closer + 1 - _position };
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
                               .text = std::string { text },
                               .value = nullptr,
                               .matching = canMatch ? FileMatching::Possible : FileMatching::None });
            _place.column = _place.endColumn;
            _start = end;
        }

        std::string_view _text;
        std::vector<std::size_t> _closers;
        SourceRange _place; ///< The place of the last part; its column is where the next one starts.
        std::vector<WordPart> _parts;
        std::size_t _start = 0;    ///< The end of the last part.
        std::size_t _position = 0; ///< What has been looked at.
    };
} // namespace

bool isVariableName(std::string_view text) noexcept
{
    return !text.empty() && !isDigit(text.front()) && std::ranges::all_of(text, [](char character) {
        return isDigit(character) || isLetter(character) || character == '_';
    });
}

std::string commandInsteadOf(std::string_view source, std::string_view ends)
{
    constexpr auto MaxRepeatedCommand = std::size_t { 60 };
    auto const isBacktick = source.starts_with('`');
    // Only the start matters, and the source can be long.
    source = source.substr(0, MaxRepeatedCommand + 3);
    auto const rest = source.substr(0, source.find_first_of(ends)).substr(isBacktick ? 1 : 2);
    auto const command = rest.substr(0, rest.find(isBacktick ? '`' : ')'));
    // If there are others in it, this is not where it ends.
    auto const isSimple = command.size() < std::min(rest.size(), MaxRepeatedCommand)
                          && command.find_first_of("($`") == std::string_view::npos;
    return isSimple ? std::format("(& {})?", command) : "(& command)?";
}

std::optional<WordMistake> findWordMistake(std::string_view text, WordPosition position)
{
    auto const* const rule =
        findRowIf(MistakeRules, [&](MistakeRule const& row) { return row.isIn(text, position); });
    return rule != nullptr ? std::optional { rule->mistake } : std::nullopt;
}

std::vector<WordPart> splitWord(std::string_view text, SourceRange range, WordPosition position)
{
    return BareWord { text, range }.split(position);
}

} // namespace endo::frontend::syntax
