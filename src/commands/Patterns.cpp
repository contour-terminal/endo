// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>
#include <core/platform/FileSystem.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <commands/CommandError.hpp>
#include <commands/Patterns.hpp>

namespace endo::commands
{

namespace
{
    /// The characters with a meaning in a pattern.
    constexpr auto SpecialCharacters = std::string_view { "*?[]\\" };

    /// A byte that is not part of a UTF-8 character counts as a character with this number and its own added,
    /// which no character of Unicode has.
    constexpr auto InvalidByteBase = char32_t { 0x11'0000 };

    /// One character of a text.
    struct Character
    {
        char32_t number = 0;    ///< Its code point, or see InvalidByteBase.
        std::string_view bytes; ///< Its text.
    };

    /// Takes the first character of @p text, which is not empty, away from it and returns it.
    Character takeCharacter(std::string_view& text)
    {
        /// By the number of its bytes, the lowest code point that needs so many.
        constexpr auto Lowest = std::array<char32_t, 5> { 0, 0, 0x80, 0x800, 0x1'0000 };

        auto const lead = static_cast<uint8_t>(text.front());
        auto const size =
            lead < 0b1000'0000 ? std::size_t { 1 } : static_cast<std::size_t>(std::countl_one(lead));
        auto const bytes = text.substr(0, size);
        auto number = size == 1 ? char32_t { lead } : static_cast<char32_t>(lead & (0b0111'1111U >> size));
        auto isValid = bytes.size() == size && size < Lowest.size() && (size > 1 || lead < 0b1000'0000);
        for (auto const byte: bytes | std::views::drop(1))
        {
            auto const bits = static_cast<uint8_t>(byte);
            isValid = isValid && (bits & 0b1100'0000U) == 0b1000'0000U;
            number = (number << 6U) | (bits & 0b0011'1111U);
        }
        isValid = isValid && number >= Lowest[size] && number < InvalidByteBase
                  && (number < 0xD800 || number > 0xDFFF);
        auto const result = isValid
                                ? Character { .number = number, .bytes = bytes }
                                : Character { .number = InvalidByteBase + lead, .bytes = text.substr(0, 1) };
        text.remove_prefix(result.bytes.size());
        return result;
    }

    /// The numbers of the characters of @p text.
    std::vector<char32_t> numbersOf(std::string_view text)
    {
        auto numbers = std::vector<char32_t> {};
        while (!text.empty())
            numbers.push_back(takeCharacter(text).number);
        return numbers;
    }

    /// One character of a pattern.
    struct Symbol
    {
        Character character;
        bool isSpecial = false; ///< Whether it can have a meaning, since there is no `\` in front.

        /// Whether it is @p sign with its meaning.
        [[nodiscard]] bool is(char32_t sign) const { return isSpecial && character.number == sign; }
    };

    using Symbols = std::span<Symbol const>;

    /// Reads a pattern, without the `\` that make characters ordinary.
    std::vector<Symbol> readSymbols(std::string_view pattern, PathStyle style)
    {
        auto symbols = std::vector<Symbol> {};
        while (!pattern.empty())
        {
            auto const character = takeCharacter(pattern);
            auto const isEscape =
                character.number == '\\' && !pattern.empty()
                && (style == PathStyle::Posix || SpecialCharacters.contains(pattern.front()));
            symbols.push_back(Symbol { .character = isEscape ? takeCharacter(pattern) : character,
                                       .isSpecial = !isEscape });
        }
        return symbols;
    }

    /// What stands between the parts of a path.
    char separatorOf(PathStyle style)
    {
        return style == PathStyle::Windows ? '\\' : '/';
    }

    /// Whether @p symbol separates parts. One with a `\` in front does so, too: no name can have it.
    bool isSeparator(Symbol const& symbol, PathStyle style)
    {
        auto const number = symbol.character.number;
        return number == '/' || (style == PathStyle::Windows && number == '\\');
    }

    /// The text of @p symbols.
    std::string textOf(Symbols symbols)
    {
        auto text = std::string {};
        for (auto const& symbol: symbols)
            text += symbol.character.bytes;
        return text;
    }

    /// What a pattern consists of, one after the other.
    enum class Section : uint8_t
    {
        Name,
        Separators,
    };

    /// How many symbols at the start of @p symbols belong to such a section.
    std::size_t sizeOf(Section section, Symbols symbols, PathStyle style)
    {
        auto const end = std::ranges::find_if(symbols, [&](Symbol const& symbol) {
            return isSeparator(symbol, style) != (section == Section::Separators);
        });
        return static_cast<std::size_t>(end - symbols.begin());
    }

    /// How many symbols at the start of a pattern are its root: `/`, or on Windows `C:\` or
    /// `\\server\share\`.
    std::size_t rootSize(Symbols symbols, PathStyle style)
    {
        auto const separators = sizeOf(Section::Separators, symbols, style);
        if (style == PathStyle::Posix)
            return separators;
        auto const isLetter = [](char32_t number) {
            return (number >= 'a' && number <= 'z') || (number >= 'A' && number <= 'Z');
        };
        if (symbols.size() >= 2 && isLetter(symbols[0].character.number)
            && symbols[1].character.number == ':')
            return 2 + sizeOf(Section::Separators, symbols.subspan(2), style);
        auto size = separators;
        if (separators == 2)
            for (auto const section:
                 { Section::Name, Section::Separators, Section::Name, Section::Separators })
                size += sizeOf(section, symbols.subspan(size), style);
        return size;
    }

    /// The characters from one to another.
    struct Range
    {
        char32_t first = 0;
        char32_t last = 0;
    };

    /// Something in a pattern that matches characters of a name.
    struct Token
    {
        bool isAnyText = false; ///< Whether it is `*`. Otherwise it matches one character.
        bool isNegated = false; ///< Whether it matches the characters that are in none of the ranges.
        std::vector<Range> ranges;

        /// Whether it matches this one character.
        [[nodiscard]] bool matches(char32_t character) const
        {
            auto const isInside = std::ranges::any_of(ranges, [character](Range const& range) {
                return range.first <= character && character <= range.last;
            });
            return isInside != isNegated;
        }
    };

    /// A part of a pattern, between two separators.
    struct Part
    {
        std::vector<Token> tokens;
        std::string text;           ///< What it matches, if it has no wildcards.
        std::string separators;     ///< What stands behind it, empty at the end of the pattern.
        bool hasWildcards = false;  ///< Whether it can match more than one name.
        bool isRecursive = false;   ///< Whether it is `**`.
        bool startsWithDot = false; ///< Whether it can match a name that starts with a `.`.
    };

    /// Reads a set of characters such as `[a-z]` at the start of @p symbols and takes it away from there.
    /// Nothing if there is no set.
    std::optional<Token> takeSet(Symbols& symbols)
    {
        if (!symbols.front().is('['))
            return std::nullopt;
        auto const end = std::ranges::find_if(symbols, [](Symbol const& symbol) { return symbol.is(']'); });
        if (end == symbols.end())
            return std::nullopt;
        auto const size = static_cast<std::size_t>(end - symbols.begin());
        auto content = symbols.subspan(1, size - 1);
        auto result = Token {};
        if (!content.empty() && (content.front().is('!') || content.front().is('^')))
        {
            result.isNegated = true;
            content = content.subspan(1);
        }
        if (content.empty())
            return std::nullopt;
        while (!content.empty())
        {
            auto const isRange = content.size() >= 3 && content[1].is('-');
            auto const used = std::size_t { isRange ? 3U : 1U };
            result.ranges.push_back(Range { .first = content.front().character.number,
                                            .last = content[used - 1].character.number });
            content = content.subspan(used);
        }
        symbols = symbols.subspan(size + 1);
        return result;
    }

    /// Reads a part without its separators.
    Part readPart(Symbols symbols)
    {
        auto part = Part { .text = textOf(symbols) };
        part.startsWithDot = symbols.front().character.number == '.';
        part.isRecursive = symbols.size() == 2 && symbols[0].is('*') && symbols[1].is('*');
        while (!symbols.empty())
        {
            if (auto set = takeSet(symbols))
            {
                part.hasWildcards = true;
                part.tokens.push_back(*std::move(set));
                continue;
            }
            auto const& symbol = symbols.front();
            auto const number = symbol.character.number;
            if (symbol.is('*'))
                part.tokens.push_back(Token { .isAnyText = true });
            else if (symbol.is('?'))
                part.tokens.push_back(Token { .isNegated = true });
            else
                part.tokens.push_back(Token { .ranges = { Range { .first = number, .last = number } } });
            part.hasWildcards = part.hasWildcards || symbol.is('*') || symbol.is('?');
            symbols = symbols.subspan(1);
        }
        return part;
    }

    /// Whether a part with wildcards matches a name.
    bool matches(Part const& part, std::string_view name)
    {
        if (name.starts_with('.') && !part.startsWithDot)
            return false;
        auto const characters = numbersOf(name);
        auto const& tokens = part.tokens;
        auto position = std::size_t { 0 };
        auto token = std::size_t { 0 };
        // Behind the last `*`, and the first character that it does not cover. If something does not match,
        // it covers one more. No earlier `*` has to be tried again, so this takes at most the product of both
        // sizes.
        auto behindStar = std::optional<std::size_t> {};
        auto uncovered = std::size_t { 0 };
        while (position < characters.size())
        {
            if (token < tokens.size() && tokens[token].isAnyText)
            {
                ++token;
                behindStar = token;
                uncovered = position;
            }
            else if (token < tokens.size() && tokens[token].matches(characters[position]))
            {
                ++token;
                ++position;
            }
            else if (behindStar)
            {
                ++uncovered;
                token = *behindStar;
                position = uncovered;
            }
            else
            {
                return false;
            }
        }
        return std::ranges::all_of(tokens | std::views::drop(token), &Token::isAnyText);
    }

    /// The paths found so far: as the user gets them, and as the file system needs them. All of them are
    /// there, and those that end with a separator are directories. In the order of the bytes.
    using Places = std::map<std::string, std::filesystem::path>;

    /// Why a search has no result.
    using Failure = std::variant<CommandError, Stopped>;

    using Entries = std::vector<core::platform::FileSystem::DirectoryEntry>;

    /// How many entries of a directory, or paths, are looked at between two questions whether to stop.
    constexpr auto EntriesPerQuestion = std::ptrdiff_t { 1024 };

    /// Finds the files of a pattern, one part after the other.
    class Search
    {
      public:
        /// @param pattern The whole pattern, for messages.
        /// @param fileSystem Where to look; must outlive this object.
        /// @param style How the pattern is written.
        /// @param stop Whether to end; must outlive this object.
        Search(std::string_view pattern,
               core::platform::FileSystem const& fileSystem,
               PathStyle style,
               std::function<bool()> const& stop):
            _pattern { pattern }, _fileSystem { fileSystem }, _style { style }, _stop { stop }
        {
        }

        /// @param places Directories.
        /// @param part The next part of the pattern.
        /// @return What it matches in them, or why there is no result.
        [[nodiscard]] std::expected<Places, Failure> follow(Places const& places, Part const& part) const
        {
            if (part.isRecursive)
                return followRecursive(places, part);
            if (part.hasWildcards)
                return followWildcards(places, part);
            return followText(places, part);
        }

      private:
        /// Reads a directory, unless the search is to end.
        [[nodiscard]] std::expected<Entries, Failure> read(std::filesystem::path const& directory) const
        {
            if (_stop())
                return std::unexpected { Stopped {} };
            return _fileSystem.listDirectory(directory).transform_error([this](std::string const& reason) {
                return Failure { CommandError {
                    .message = std::format("cannot expand '{}': {}", _pattern, reason) } };
            });
        }

        /// Whether to end in front of the entry or path with this index.
        [[nodiscard]] bool isStoppedAt(std::ptrdiff_t index) const
        {
            return index % EntriesPerQuestion == EntriesPerQuestion - 1 && _stop();
        }

        [[nodiscard]] std::expected<Places, Failure> followText(Places const& places, Part const& part) const
        {
            auto result = Places {};
            for (auto const& [index, place]: std::views::enumerate(places))
            {
                if (isStoppedAt(index))
                    return std::unexpected { Stopped {} };
                auto const& [text, path] = place;
                auto next = path / core::pathFromTrustedUtf8(part.text);
                // A symbolic link that leads nowhere is there as well.
                auto const isThere = part.separators.empty()
                                         ? _fileSystem.exists(next) || _fileSystem.isSymlink(next)
                                         : _fileSystem.isDirectory(next);
                if (isThere)
                    result.emplace(text + part.text + part.separators, std::move(next));
            }
            return result;
        }

        [[nodiscard]] std::expected<Places, Failure> followWildcards(Places const& places,
                                                                     Part const& part) const
        {
            auto result = Places {};
            for (auto const& [text, path]: places)
            {
                auto const entries = read(path);
                if (!entries)
                    return std::unexpected { entries.error() };
                for (auto const& [index, entry]: std::views::enumerate(*entries))
                {
                    if (isStoppedAt(index))
                        return std::unexpected { Stopped {} };
                    auto const name = core::pathToUtf8(entry.path.filename());
                    if (matches(part, name) && (part.separators.empty() || entry.isDirectory))
                        result.emplace(text + name + part.separators, entry.path);
                }
            }
            return result;
        }

        [[nodiscard]] std::expected<Places, Failure> followRecursive(Places const& places,
                                                                     Part const& part) const
        {
            auto const isLast = part.separators.empty();
            auto const separators = isLast ? std::string(1, separatorOf(_style)) : part.separators;
            auto directories = places;
            auto contents = Places {};
            auto unread = std::vector<Places::value_type> { places.begin(), places.end() };
            while (!unread.empty())
            {
                auto const [text, path] = std::move(unread.back());
                unread.pop_back();
                auto const entries = read(path);
                if (!entries)
                    return std::unexpected { entries.error() };
                for (auto const& [index, entry]: std::views::enumerate(*entries))
                {
                    if (isStoppedAt(index))
                        return std::unexpected { Stopped {} };
                    auto const name = core::pathToUtf8(entry.path.filename());
                    if (name.starts_with('.'))
                        continue;
                    if (isLast)
                        contents.emplace(text + name, entry.path);
                    if (!entry.isDirectory || entry.isSymlink)
                        continue;
                    auto const [added, isNew] =
                        directories.emplace(std::format("{}{}{}", text, name, separators), entry.path);
                    if (isNew)
                        unread.emplace_back(*added);
                }
            }
            return isLast ? contents : directories;
        }

        std::string_view _pattern;
        core::platform::FileSystem const& _fileSystem;
        PathStyle _style = NativePathStyle;
        std::function<bool()> const& _stop;
    };

    /// What to say if nothing matches.
    std::string noMatch(std::string_view pattern, Symbols symbols, PathStyle style)
    {
        auto const isOrdinaryWildcard = [](Symbol const& symbol) {
            auto const number = symbol.character.number;
            return !symbol.isSpecial && (number == '*' || number == '?' || number == '[');
        };
        // Somebody may have meant the `\` in `src\*.c` as a separator.
        auto const* const hint =
            style == PathStyle::Windows && std::ranges::any_of(symbols, isOrdinaryWildcard)
                ? "; a '\\' in front of a wildcard makes it ordinary, use '/' between directories"
                : "";
        return std::format("no file matches '{}'{}", pattern, hint);
    }
} // namespace

std::expected<std::vector<std::string>, std::variant<CommandError, Stopped>> expand(
    std::string_view pattern,
    core::platform::FileSystem const& fileSystem,
    std::filesystem::path const& workingDirectory,
    PathStyle style,
    std::function<bool()> const& stop)
{
    auto const allSymbols = readSymbols(pattern, style);
    auto symbols = Symbols { allSymbols };
    auto const root = textOf(symbols.first(rootSize(symbols, style)));
    symbols = symbols.subspan(rootSize(symbols, style));

    auto const search = Search { pattern, fileSystem, style, stop };
    auto places = Places {};
    // With an absolute path on the right, `/` returns only that.
    auto const start = workingDirectory / core::pathFromTrustedUtf8(root);
    if (root.empty() || fileSystem.isDirectory(start))
        places.emplace(root, start);
    while (!symbols.empty())
    {
        auto const size = sizeOf(Section::Name, symbols, style);
        auto part = readPart(symbols.first(size));
        symbols = symbols.subspan(size);
        auto const separators = symbols.first(sizeOf(Section::Separators, symbols, style));
        part.separators = textOf(separators);
        symbols = symbols.subspan(separators.size());

        auto next = search.follow(places, part);
        if (!next)
            return std::unexpected { std::move(next).error() };
        places = *std::move(next);
    }

    // What an empty pattern leaves, and `**/` for the working directory itself.
    places.erase("");
    if (places.empty())
        return std::unexpected { CommandError { .message = noMatch(pattern, allSymbols, style) } };
    return places | std::views::keys | std::views::transform([](std::string const& path) {
               // Otherwise the file would look like an option.
               return path.starts_with('-') ? std::format("./{}", path) : path;
           })
           | std::ranges::to<std::vector>();
}

std::string quote(std::string_view text)
{
    auto result = std::string {};
    for (auto const character: text)
    {
        if (SpecialCharacters.contains(character))
            result += '\\';
        result += character;
    }
    return result;
}

} // namespace endo::commands
