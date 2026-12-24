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

    /// Whether @p path, in the style of Windows, is a network path as it is written: two `\`, and no more,
    /// and then a single separator behind the name of the server. quote() makes four `\` of the first two,
    /// and doubles all others.
    bool isNetworkPathAsWritten(std::string_view path)
    {
        if (!path.starts_with(R"(\\)") || path.substr(2).starts_with('\\'))
            return false;
        auto const next = path.find_first_of("\\/", 2);
        return next != std::string_view::npos && !path.substr(next).starts_with(R"(\\)");
    }

    /// Reads a path in which no `\` makes a character ordinary.
    std::vector<Symbol> readSymbolsAsWritten(std::string_view path)
    {
        auto symbols = std::vector<Symbol> {};
        while (!path.empty())
            symbols.push_back(Symbol { .character = takeCharacter(path), .isSpecial = true });
        return symbols;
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

    /// Whether @p symbols start with a drive such as `C:`.
    bool startWithDrive(Symbols symbols)
    {
        if (symbols.size() < 2 || symbols[1].character.number != ':')
            return false;
        auto const letter = symbols[0].character.number;
        return (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z');
    }

    /// How many symbols at the start of a pattern are its root: `/`, or on Windows `C:\` or
    /// `\\server\share\`.
    std::size_t rootSize(Symbols symbols, PathStyle style)
    {
        auto const separators = sizeOf(Section::Separators, symbols, style);
        if (style == PathStyle::Posix)
            return separators;
        if (startWithDrive(symbols))
            return 2 + sizeOf(Section::Separators, symbols.subspan(2), style);
        auto size = separators;
        if (separators == 2)
            for (auto const section:
                 { Section::Name, Section::Separators, Section::Name, Section::Separators })
                size += sizeOf(section, symbols.subspan(size), style);
        return size;
    }

    /// The text of a root, where repeated separators count as one, except for the two in front of a server.
    std::string rootText(Symbols root, PathStyle style)
    {
        auto const isServer =
            style == PathStyle::Windows && root.size() > 2 && sizeOf(Section::Separators, root, style) == 2;
        auto text = isServer ? textOf(root.first(1)) : std::string {};
        auto isRepeated = false;
        for (auto const& symbol: root.subspan(isServer ? 1 : 0))
        {
            auto const isOne = isSeparator(symbol, style);
            if (!isOne || !isRepeated)
                text += symbol.character.bytes;
            isRepeated = isOne;
        }
        return text;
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
        std::string separator;      ///< What stands behind it, empty at the end of the pattern.
        std::string separatorBelow; ///< What `**` puts between the directories that it finds.
        bool hasWildcards = false;  ///< Whether it can match more than one name.
        bool isRecursive = false;   ///< Whether it is `**`.
        bool startsWithDot = false; ///< Whether it can match a name that starts with a `.`.
    };

    /// Reads a set of characters such as `[a-z]` at the start of @p symbols and takes it away from there.
    /// @return The set, nothing if there is none, or what is wrong with it.
    std::expected<std::optional<Token>, std::string> takeSet(Symbols& symbols)
    {
        if (!symbols.front().is('['))
            return std::nullopt;
        auto result = Token {};
        auto content = symbols.subspan(1);
        if (!content.empty() && (content.front().is('!') || content.front().is('^')))
        {
            result.isNegated = true;
            content = content.subspan(1);
        }
        if (content.empty())
            return std::nullopt;
        // A `]` that comes first belongs to the set.
        auto const end = std::ranges::find_if(
            content.begin() + 1, content.end(), [](Symbol const& symbol) { return symbol.is(']'); });
        if (end == content.end())
            return std::nullopt;
        auto const size = static_cast<std::size_t>(end - content.begin());
        symbols = content.subspan(size + 1);
        content = content.first(size);
        while (!content.empty())
        {
            auto const isRange = content.size() >= 3 && content[1].is('-');
            auto const used = std::size_t { isRange ? 3U : 1U };
            auto const& first = content.front().character;
            auto const& last = content[used - 1].character;
            if (last.number < first.number)
                return std::unexpected { std::format(
                    "the range '{}-{}' is reversed", first.bytes, last.bytes) };
            result.ranges.push_back(Range { .first = first.number, .last = last.number });
            content = content.subspan(used);
        }
        return result;
    }

    /// Reads a part without its separator.
    /// @return The part, or what is wrong with it.
    std::expected<Part, std::string> readPart(Symbols symbols)
    {
        auto part = Part { .text = textOf(symbols) };
        part.startsWithDot = symbols.front().character.number == '.';
        part.isRecursive = symbols.size() == 2 && symbols[0].is('*') && symbols[1].is('*');
        while (!symbols.empty())
        {
            auto set = takeSet(symbols);
            if (!set)
                return std::unexpected { std::move(set).error() };
            if (*set)
            {
                part.hasWildcards = true;
                part.tokens.push_back(**std::move(set));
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

    /// A pattern, taken apart.
    struct Pattern
    {
        std::string root; ///< Empty if it is relative.
        std::vector<Part> parts;
    };

    /// @return The pattern, or what is wrong with it.
    std::expected<Pattern, std::string> readPattern(Symbols symbols, PathStyle style)
    {
        auto const root = symbols.first(rootSize(symbols, style));
        auto pattern = Pattern { .root = rootText(root, style) };
        symbols = symbols.subspan(root.size());
        // A `**` at the end has no separator of its own and takes the one before.
        auto lastSeparator = std::string { "/" };
        auto const inRoot = pattern.root.find_last_of(style == PathStyle::Windows ? "/\\" : "/");
        if (inRoot != std::string::npos)
            lastSeparator = pattern.root.substr(inRoot, 1);
        while (!symbols.empty())
        {
            auto const name = symbols.first(sizeOf(Section::Name, symbols, style));
            // It would replace everything in front of it.
            if (style == PathStyle::Windows && startWithDrive(name))
                return std::unexpected { std::format("the drive '{}' is not at the start",
                                                     textOf(name.first(2))) };
            auto part = readPart(name);
            if (!part)
                return std::unexpected { std::move(part).error() };
            symbols = symbols.subspan(name.size());
            auto const separators = symbols.first(sizeOf(Section::Separators, symbols, style));
            part->separator = textOf(separators.first(std::min(separators.size(), std::size_t { 1 })));
            symbols = symbols.subspan(separators.size());
            if (!part->separator.empty())
                lastSeparator = part->separator;
            part->separatorBelow = lastSeparator;
            pattern.parts.push_back(*std::move(part));
        }
        return pattern;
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

    /// The paths found so far, each with the text the user gets for it. All of them are there, and those
    /// whose text ends with a separator are directories. A file has a single path, but can have several
    /// texts, as `a/a/b` and `a\a/b` for `**\a/**`.
    using Places = std::map<std::filesystem::path, std::string>;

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
        /// @param stop Whether to end; must outlive this object.
        Search(std::string_view pattern,
               core::platform::FileSystem const& fileSystem,
               std::function<bool()> const& stop):
            _pattern { pattern }, _fileSystem { fileSystem }, _stop { stop }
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
                auto const& [path, text] = place;
                auto next = path / core::pathFromTrustedUtf8(part.text);
                // A symbolic link that leads nowhere is there as well.
                auto const isThere = part.separator.empty()
                                         ? _fileSystem.exists(next) || _fileSystem.isSymlink(next)
                                         : _fileSystem.isDirectory(next);
                if (isThere)
                    result.emplace(std::move(next), text + part.text + part.separator);
            }
            return result;
        }

        [[nodiscard]] std::expected<Places, Failure> followWildcards(Places const& places,
                                                                     Part const& part) const
        {
            auto result = Places {};
            for (auto const& [path, text]: places)
            {
                auto const entries = read(path);
                if (!entries)
                    return std::unexpected { entries.error() };
                for (auto const& [index, entry]: std::views::enumerate(*entries))
                {
                    if (isStoppedAt(index))
                        return std::unexpected { Stopped {} };
                    auto const name = core::pathToUtf8(entry.path.filename());
                    if (matches(part, name) && (part.separator.empty() || entry.isDirectory))
                        result.emplace(entry.path, text + name + part.separator);
                }
            }
            return result;
        }

        [[nodiscard]] std::expected<Places, Failure> followRecursive(Places const& places,
                                                                     Part const& part) const
        {
            auto const isLast = part.separator.empty();
            auto directories = places;
            auto contents = Places {};
            auto unread = std::vector<Places::value_type> { places.begin(), places.end() };
            while (!unread.empty())
            {
                auto const [path, text] = std::move(unread.back());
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
                        contents.emplace(entry.path, text + name);
                    if (!entry.isDirectory || entry.isSymlink)
                        continue;
                    auto const [added, isNew] = directories.emplace(
                        entry.path, std::format("{}{}{}", text, name, part.separatorBelow));
                    if (isNew)
                        unread.emplace_back(*added);
                }
            }
            return isLast ? contents : directories;
        }

        std::string_view _pattern;
        core::platform::FileSystem const& _fileSystem;
        std::function<bool()> const& _stop;
    };

    /// What to say behind the message that nothing is there; empty if there is nothing to add.
    std::string_view separatorHint(Symbols symbols, PathStyle style)
    {
        auto const isOrdinaryWildcard = [](Symbol const& symbol) {
            auto const number = symbol.character.number;
            return !symbol.isSpecial && (number == '*' || number == '?' || number == '[');
        };
        // Somebody may have meant the `\` in `src\*.c` as a separator.
        return style == PathStyle::Windows && std::ranges::any_of(symbols, isOrdinaryWildcard)
                   ? "; a '\\' in front of a wildcard makes it ordinary, use '/' between directories"
                   : "";
    }
} // namespace

std::expected<std::vector<std::string>, std::variant<CommandError, Stopped>> expand(
    std::string_view pattern,
    core::platform::FileSystem const& fileSystem,
    std::filesystem::path const& workingDirectory,
    PathStyle style,
    std::function<bool()> const& stop)
{
    auto const symbols = readSymbols(pattern, style);
    auto const nothing = [&] {
        return std::unexpected { CommandError {
            .message = std::format("no file matches '{}'{}", pattern, separatorHint(symbols, style)) } };
    };
    // No name has this character, but the system would take it for the end of the path.
    if (pattern.contains('\0'))
        return nothing();
    auto const parsed = readPattern(symbols, style);
    if (!parsed)
        return std::unexpected { CommandError {
            .message = std::format("'{}' is not a valid pattern: {}", pattern, parsed.error()) } };

    auto const search = Search { pattern, fileSystem, stop };
    auto places = Places {};
    // With an absolute path on the right, `/` returns only that.
    auto const start = workingDirectory / core::pathFromTrustedUtf8(parsed->root);
    if (parsed->root.empty() || fileSystem.isDirectory(start))
        places.emplace(start, parsed->root);
    for (auto const& part: parsed->parts)
    {
        auto next = search.follow(places, part);
        if (!next)
            return std::unexpected { std::move(next).error() };
        places = *std::move(next);
    }

    auto paths = places | std::views::values | std::ranges::to<std::vector>();
    // What an empty pattern leaves, and `**/` for the working directory itself.
    std::erase(paths, "");
    if (paths.empty())
        return nothing();
    std::ranges::sort(paths);
    // Otherwise the file would look like an option.
    for (auto& path: paths)
        if (path.starts_with('-'))
            path.insert(0, "./");
    return paths;
}

std::expected<ListedPath, std::string> readListedPath(std::string_view path, PathStyle style)
{
    auto const symbols = style == PathStyle::Windows && isNetworkPathAsWritten(path)
                             ? readSymbolsAsWritten(path)
                             : readSymbols(path, style);
    auto result =
        ListedPath { .path = textOf(symbols), .matches = {}, .hint = separatorHint(symbols, style) };

    auto name = Symbols { symbols };
    auto const lastSeparator = std::ranges::find_if(
        symbols | std::views::reverse, [style](Symbol const& symbol) { return isSeparator(symbol, style); });
    name = name.subspan(static_cast<std::size_t>(lastSeparator.base() - symbols.begin()));
    // In `C:*`, the drive is not part of the name.
    if (style == PathStyle::Windows && startWithDrive(name))
        name = name.subspan(2);
    if (name.empty())
        return result;

    auto part = readPart(name);
    if (!part)
        return std::unexpected { std::move(part).error() };
    if (part->hasWildcards)
    {
        part->startsWithDot = true;
        result.matches = [last = *std::move(part)](std::string_view candidate) {
            return matches(last, candidate);
        };
    }
    return result;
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
