// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <libunicode/convert.h>
#include <libunicode/utf8_grapheme_segmenter.h>
#include <runtime/natives/Text.hpp>

namespace endo::runtime::natives
{

namespace
{
    constexpr auto Digits = std::string_view { "0123456789" };

    /// The first and the last surrogate.
    constexpr auto FirstSurrogate = char32_t { 0xD800 };
    constexpr auto LastSurrogate = char32_t { 0xDFFF };

    /// Beyond any exponent that matters, yet far from the limits of the type.
    constexpr auto HugeExponent = int64_t { 1 } << 60;

    constexpr auto ReadBits = int64_t { 0b100'100'100 };
    constexpr auto WriteBits = int64_t { 0b010'010'010 };
    constexpr auto ExecuteBits = int64_t { 0b001'001'001 };

    /// Whether @p character is between @p first and @p last.
    constexpr bool isBetween(char character, char first, char last)
    {
        return first <= character && character <= last;
    }

    /// Takes the digits at the start of @p text away from it and returns them.
    std::string_view takeDigits(std::string_view& text)
    {
        auto const digits = text.substr(0, text.find_first_not_of(Digits));
        text.remove_prefix(digits.size());
        return digits;
    }

    /// The parts of a floating point number in decimal: whole.fraction * 10^exponent.
    struct Decimal
    {
        std::string_view whole;
        std::string_view fraction;
        int64_t exponent = 0; ///< At most HugeExponent away from 0.
    };

    /// Reads the text of a number without its sign, or nothing if it is not built as parseF64() says.
    std::optional<Decimal> readDecimal(std::string_view text)
    {
        auto result = Decimal {};
        result.whole = takeDigits(text);
        if (result.whole.empty())
            return std::nullopt;
        if (text.starts_with('.'))
        {
            text.remove_prefix(1);
            result.fraction = takeDigits(text);
            if (result.fraction.empty())
                return std::nullopt;
        }
        if (text.starts_with('e') || text.starts_with('E'))
        {
            text.remove_prefix(1);
            auto const isNegative = text.starts_with('-');
            if (isNegative || text.starts_with('+'))
                text.remove_prefix(1);
            auto const digits = takeDigits(text);
            if (digits.empty())
                return std::nullopt;
            auto exponent = int64_t { 0 };
            auto const read = std::from_chars(digits.data(), digits.data() + digits.size(), exponent);
            if (read.ec != std::errc {})
                exponent = HugeExponent;
            exponent = std::min(exponent, HugeExponent);
            result.exponent = isNegative ? -exponent : exponent;
        }
        if (!text.empty())
            return std::nullopt;
        return result;
    }

    /// Whether @p number is 1 or more, rather than below that.
    bool isLarge(Decimal const& number)
    {
        auto const inWhole = number.whole.find_first_not_of('0');
        if (inWhole != std::string_view::npos)
            return static_cast<int64_t>(number.whole.size() - inWhole) + number.exponent > 0;
        auto const inFraction = number.fraction.find_first_not_of('0');
        return inFraction != std::string_view::npos && std::cmp_greater(number.exponent, inFraction);
    }

    /// How often @p part, which is not empty, occurs in @p text, from left to right.
    std::size_t countOf(std::string_view part, std::string_view text)
    {
        auto count = std::size_t { 0 };
        auto found = text.find(part);
        while (found != std::string_view::npos)
        {
            ++count;
            found = text.find(part, found + part.size());
        }
        return count;
    }

    /// The only code point of @p text, or nothing if it has none or more.
    std::optional<char32_t> onlyCodepoint(std::string_view text)
    {
        auto const all = unicode::from_utf8<char32_t>(text);
        return all.size() == 1 ? std::optional { all.front() } : std::nullopt;
    }
} // namespace

std::string trim(std::string_view text)
{
    constexpr auto WhiteSpace = std::string_view { " \t\n\r" };
    auto const first = text.find_first_not_of(WhiteSpace);
    if (first == std::string_view::npos)
        return {};
    return std::string { text.substr(first, text.find_last_not_of(WhiteSpace) - first + 1) };
}

std::string toLower(std::string_view text)
{
    return text | std::views::transform([](char character) {
               return isBetween(character, 'A', 'Z') ? static_cast<char>(character - 'A' + 'a') : character;
           })
           | std::ranges::to<std::string>();
}

std::string toUpper(std::string_view text)
{
    return text | std::views::transform([](char character) {
               return isBetween(character, 'a', 'z') ? static_cast<char>(character - 'a' + 'A') : character;
           })
           | std::ranges::to<std::string>();
}

bool contains(std::string_view part, std::string_view text)
{
    return text.contains(part);
}

bool startsWith(std::string_view start, std::string_view text)
{
    return text.starts_with(start);
}

bool endsWith(std::string_view end, std::string_view text)
{
    return text.ends_with(end);
}

std::optional<std::string> replace(std::string_view part, std::string_view replacement, std::string_view text)
{
    if (part.empty())
        return std::string { text };
    auto const count = countOf(part, text);
    auto const keptSize = text.size() - (count * part.size());
    if (keptSize > MaxTextSize
        || (!replacement.empty() && count > (MaxTextSize - keptSize) / replacement.size()))
        return std::nullopt;
    auto result = std::string {};
    result.reserve(keptSize + (count * replacement.size()));
    auto found = text.find(part);
    while (found != std::string_view::npos)
    {
        result += text.substr(0, found);
        result += replacement;
        text.remove_prefix(found + part.size());
        found = text.find(part);
    }
    result += text;
    return result;
}

std::vector<std::string> split(std::string_view separator, std::string_view text)
{
    if (separator.empty())
        return graphemes(text);
    auto parts = std::vector<std::string> {};
    auto found = text.find(separator);
    while (found != std::string_view::npos)
    {
        parts.emplace_back(text.substr(0, found));
        text.remove_prefix(found + separator.size());
        found = text.find(separator);
    }
    parts.emplace_back(text);
    return parts;
}

std::vector<std::string> lines(std::string_view text)
{
    auto result = split("\n", text);
    // What follows the last line feed is a line only if there is something.
    if (result.back().empty())
        result.pop_back();
    for (auto& line: result)
        if (line.ends_with('\r'))
            line.pop_back();
    return result;
}

std::optional<std::string> join(std::string_view separator, std::span<std::string const> texts)
{
    // Neither addition can overflow: both sizes are below half of what the type holds.
    auto size = std::size_t { 0 };
    for (auto const& [index, text]: std::views::enumerate(texts))
    {
        size += text.size() + (index > 0 ? separator.size() : 0);
        if (size > MaxTextSize)
            return std::nullopt;
    }
    auto result = std::string {};
    result.reserve(size);
    for (auto const& [index, text]: std::views::enumerate(texts))
    {
        if (index > 0)
            result += separator;
        result += text;
    }
    return result;
}

std::optional<std::string> repeat(int64_t count, std::string_view text)
{
    if (count <= 0 || text.empty())
        return std::string {};
    if (std::cmp_greater(count, MaxTextSize / text.size()))
        return std::nullopt;
    auto result = std::string {};
    result.reserve(static_cast<std::size_t>(count) * text.size());
    for ([[maybe_unused]] auto const round: std::views::iota(int64_t { 0 }, count))
        result += text;
    return result;
}

std::vector<int64_t> bytes(std::string_view text)
{
    return text | std::views::transform([](char byte) { return int64_t { static_cast<uint8_t>(byte) }; })
           | std::ranges::to<std::vector>();
}

std::vector<int64_t> codepoints(std::string_view text)
{
    return unicode::from_utf8<char32_t>(text)
           | std::views::transform([](char32_t codepoint) { return static_cast<int64_t>(codepoint); })
           | std::ranges::to<std::vector>();
}

std::vector<std::string> graphemes(std::string_view text)
{
    auto result = std::vector<std::string> {};
    for (auto const& cluster: unicode::utf8_grapheme_segmenter { text })
        result.push_back(unicode::to_utf8(cluster));
    return result;
}

int64_t graphemeLength(std::string_view text)
{
    auto count = int64_t { 0 };
    for ([[maybe_unused]] auto const& cluster: unicode::utf8_grapheme_segmenter { text })
        ++count;
    return count;
}

std::expected<int64_t, std::string> parseI64(std::string_view text)
{
    auto number = int64_t { 0 };
    auto const [rest, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    if (error == std::errc::invalid_argument || rest != text.data() + text.size())
        return std::unexpected { std::string { "not a whole number" } };
    if (error != std::errc {})
        return std::unexpected { std::string { "the number does not fit in an i64" } };
    return number;
}

std::expected<double, std::string> parseF64(std::string_view text)
{
    if (text == "nan")
        return std::numeric_limits<double>::quiet_NaN();
    auto const sign = text.starts_with('-') ? -1.0 : 1.0;
    if (text.starts_with('-'))
        text.remove_prefix(1);
    if (text == "inf")
        return sign * std::numeric_limits<double>::infinity();

    auto const decimal = readDecimal(text);
    if (!decimal)
        return std::unexpected { std::string { "not a number" } };
    auto number = 0.0;
    // Reports numbers too close to 0 as out of range, too, and then `number` is not reliable.
    auto const read = std::from_chars(text.data(), text.data() + text.size(), number);
    if (read.ec == std::errc {})
        return sign * number;
    if (isLarge(*decimal))
        return std::unexpected { std::string { "the number is too large for an f64" } };
    return sign * 0.0;
}

std::string formatNumber(std::string_view separator, int64_t number)
{
    constexpr auto GroupSize = std::size_t { 3 };
    auto const text = std::format("{}", number);
    auto digits = std::string_view { text };
    auto result = std::string {};
    if (number < 0)
    {
        result += '-';
        digits.remove_prefix(1);
    }
    // The first group has the 1 to 3 digits that are left over.
    auto const first = ((digits.size() - 1) % GroupSize) + 1;
    result += digits.substr(0, first);
    digits.remove_prefix(first);
    while (!digits.empty())
    {
        result += separator;
        result += digits.substr(0, GroupSize);
        digits.remove_prefix(GroupSize);
    }
    return result;
}

std::vector<std::string> charRange(std::string_view first, std::string_view last)
{
    auto const from = onlyCodepoint(first);
    auto const to = onlyCodepoint(last);
    if (!from || !to || *to < *from)
        return {};
    auto result = std::vector<std::string> {};
    for (auto const number: std::views::iota(static_cast<uint32_t>(*from), static_cast<uint32_t>(*to) + 1))
        if (number < FirstSurrogate || number > LastSurrogate)
            result.push_back(unicode::to_utf8(std::u32string(1, static_cast<char32_t>(number))));
    return result;
}

std::string formatMode(int64_t bits)
{
    // The first letter stands for the highest bit.
    constexpr auto Letters = std::string_view { "rwxrwxrwx" };
    auto result = std::string { Letters };
    for (auto const& [index, letter]: std::views::enumerate(result))
        if ((bits & (int64_t { 1 } << (std::ssize(Letters) - 1 - index))) == 0)
            letter = '-';
    return result;
}

bool isReadable(int64_t bits)
{
    return (bits & ReadBits) != 0;
}

bool isWritable(int64_t bits)
{
    return (bits & WriteBits) != 0;
}

bool isExecutable(int64_t bits)
{
    return (bits & ExecuteBits) != 0;
}

} // namespace endo::runtime::natives
