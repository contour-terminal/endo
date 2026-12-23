// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <frontend/check/CommandBraces.hpp>

namespace endo::frontend
{

namespace
{
    using Words = std::vector<PiecedWord>;

    /// What stands directly in a pair of braces, not in others inside of it.
    struct Pair
    {
        std::size_t closer = 0; ///< The position of the `}`; 0 if no pair starts here.
        bool hasComma = false;
        bool hasDots = false;
    };

    /// @return For each character the pair that it starts.
    [[nodiscard]] std::vector<Pair> pairsOf(std::string_view text)
    {
        auto pairs = std::vector<Pair>(text.size());
        auto open = std::vector<std::size_t> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, text.size()))
        {
            auto const rest = text.substr(index);
            if (rest.starts_with('{'))
            {
                open.push_back(index);
            }
            else if (!open.empty())
            {
                auto& pair = pairs[open.back()];
                pair.hasComma |= rest.starts_with(',');
                pair.hasDots |= rest.starts_with("..");
                if (rest.starts_with('}'))
                {
                    pair.closer = index;
                    open.pop_back();
                }
            }
        }
        return pairs;
    }

    [[nodiscard]] std::optional<int64_t> integerFrom(std::string_view text)
    {
        auto value = int64_t { 0 };
        auto const [end, error] =
            std::from_chars(std::to_address(text.begin()), std::to_address(text.end()), value);
        return error == std::errc {} && end == std::to_address(text.end()) ? std::optional { value }
                                                                           : std::nullopt;
    }

    [[nodiscard]] constexpr bool isOneLetter(std::string_view text) noexcept
    {
        return text.size() == 1
               && ((text.front() >= 'a' && text.front() <= 'z')
                   || (text.front() >= 'A' && text.front() <= 'Z'));
    }

    /// @return Whether a number is written with zeros in front, as in `01`.
    [[nodiscard]] constexpr bool isPadded(std::string_view text) noexcept
    {
        auto const digits = text.substr(text.starts_with('-') ? 1 : 0);
        return digits.size() > 1 && digits.starts_with('0');
    }

    /// Counts from one number to another, up or down.
    [[nodiscard]] std::expected<Words, BraceMistake> count(int64_t first, int64_t last, auto const& write)
    {
        // The distance can be larger than an int64_t.
        auto const distance = first <= last ? static_cast<uint64_t>(last) - static_cast<uint64_t>(first)
                                            : static_cast<uint64_t>(first) - static_cast<uint64_t>(last);
        if (distance >= MostWords)
            return std::unexpected { BraceMistake::TooManyWords };
        auto const step = first <= last ? int64_t { 1 } : int64_t { -1 };
        return std::views::iota(std::size_t { 0 }, static_cast<std::size_t>(distance) + 1)
               | std::views::transform([&](std::size_t index) {
                     return PiecedWord { write(first + (static_cast<int64_t>(index) * step)) };
                 })
               | std::ranges::to<std::vector>();
    }

    /// @param inside What stands between the braces.
    [[nodiscard]] std::expected<Words, BraceMistake> wordsOfRange(std::string_view inside)
    {
        auto const dots = inside.find("..");
        auto const first = inside.substr(0, dots);
        auto const last = inside.substr(dots + 2);
        if (isOneLetter(first) && isOneLetter(last))
            return count(first.front(), last.front(), [](int64_t code) {
                return std::string(1, static_cast<char>(code));
            });
        auto const from = integerFrom(first);
        auto const to = integerFrom(last);
        if (!from || !to)
            return std::unexpected { BraceMistake::Range };
        auto const width = isPadded(first) || isPadded(last) ? std::max(first.size(), last.size()) : 1;
        return count(*from, *to, [&](int64_t number) { return std::format("{:0{}}", number, width); });
    }

    /// The words of a part of the text that is being read.
    class Alternatives
    {
      public:
        /// @param closer Where the braces end.
        explicit Alternatives(std::size_t closer): _closer { closer } {}

        [[nodiscard]] std::size_t closer() const noexcept { return _closer; }

        /// Adds a text to all words since the last comma.
        void append(char character)
        {
            for (auto& word: _current)
            {
                if (_isBehindBraces || word.empty())
                    word.emplace_back();
                word.back() += character;
            }
            _isBehindBraces = false;
        }

        /// Puts each of some words behind each word since the last comma.
        /// @return Whether there are not too many.
        [[nodiscard]] bool append(Words words)
        {
            if (_current.size() * words.size() > MostWords)
                return false;
            _isBehindBraces = true;
            if (_current.size() == 1 && _current.front().empty())
            {
                _current = std::move(words);
                return true;
            }
            auto all = Words {};
            all.reserve(_current.size() * words.size());
            for (auto const& start: _current)
                for (auto const& end: words)
                    std::ranges::copy(end, std::back_inserter(all.emplace_back(start)));
            _current = std::move(all);
            return true;
        }

        /// Ends an alternative. @return Whether there are not too many words.
        [[nodiscard]] bool finish()
        {
            if (_finished.size() + _current.size() > MostWords)
                return false;
            std::ranges::move(_current, std::back_inserter(_finished));
            _current = Words(1);
            return true;
        }

        [[nodiscard]] Words words() && { return std::move(_finished); }

      private:
        std::size_t _closer;
        Words _finished;              ///< The words of the alternatives so far.
        Words _current = Words(1);    ///< Those of the current one.
        bool _isBehindBraces = false; ///< Whether the next character starts a new piece.
    };
} // namespace

std::expected<Words, BraceError> expandBraces(std::string_view text)
{
    auto const tooMany = std::unexpected { BraceError { .mistake = BraceMistake::TooManyWords } };
    auto const pairs = pairsOf(text);
    // The innermost braces are last; the first one stands for the whole text. There is no recursion, since a
    // word can have any number of braces in each other.
    auto open = std::vector { Alternatives { text.size() } };
    auto index = std::size_t { 0 };
    while (index < text.size())
    {
        auto const& pair = pairs[index];
        auto const isInside = open.size() > 1;
        if (pair.closer != 0 && pair.hasComma)
        {
            open.emplace_back(pair.closer);
        }
        else if (pair.closer != 0 && pair.hasDots)
        {
            auto const length = pair.closer + 1 - index;
            auto words = wordsOfRange(text.substr(index + 1, length - 2));
            if (!words)
                return std::unexpected { BraceError {
                    .mistake = words.error(), .offset = index, .length = length } };
            if (!open.back().append(*std::move(words)))
                return tooMany;
            index = pair.closer;
        }
        else if (isInside && (text[index] == ',' || index == open.back().closer()))
        {
            if (!open.back().finish())
                return tooMany;
            if (index == open.back().closer())
            {
                auto words = std::move(open.back()).words();
                open.pop_back();
                if (!open.back().append(std::move(words)))
                    return tooMany;
            }
        }
        else
        {
            open.back().append(text[index]);
        }
        ++index;
    }
    if (!open.back().finish())
        return tooMany;
    return std::move(open.back()).words();
}

} // namespace endo::frontend
