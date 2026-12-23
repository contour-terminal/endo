// SPDX-License-Identifier: Apache-2.0
#include "TextScalars.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <clocale>
#include <cmath>
#include <cstdlib>
#include <format>
#include <limits>
#include <ranges>

namespace endo::typedtree::text
{

namespace
{
    /// The characters that UTF-8 writes with a certain number of bytes.
    struct Utf8Form
    {
        std::size_t length {}; ///< The number of bytes.
        uint32_t mask {};      ///< The bits of the first byte that tell the length.
        uint32_t lead {};      ///< What those bits are.
        char32_t first;        ///< The smallest character written so.
        char32_t last;         ///< The largest one.
    };

    constexpr auto Utf8Forms = std::to_array<Utf8Form>({
        { .length = 1, .mask = 0b1000'0000, .lead = 0b0000'0000, .first = 0x0, .last = 0x7F },
        { .length = 2, .mask = 0b1110'0000, .lead = 0b1100'0000, .first = 0x80, .last = 0x7FF },
        { .length = 3, .mask = 0b1111'0000, .lead = 0b1110'0000, .first = 0x800, .last = 0xFFFF },
        { .length = 4, .mask = 0b1111'1000, .lead = 0b1111'0000, .first = 0x1'0000, .last = 0x10'FFFF },
    });

    constexpr uint32_t ContinuationMask = 0b1100'0000;
    constexpr uint32_t ContinuationLead = 0b1000'0000;
    constexpr uint32_t PayloadMask = 0b0011'1111;
    constexpr uint32_t PayloadBits = 6;

    /// Takes the digits from the start of a text.
    std::string_view takeDigits(std::string_view& text)
    {
        auto const digits = text.substr(0, text.find_first_not_of("0123456789"));
        text.remove_prefix(digits.size());
        return digits;
    }

    /// Takes a character from the start of a text if it is there.
    bool take(std::string_view& text, char expected)
    {
        if (!text.starts_with(expected))
            return false;
        text.remove_prefix(1);
        return true;
    }

    /// @return Whether a text is a decimal number with a point or an exponent, or both.
    bool isDecimalFloat(std::string_view text)
    {
        if (!isWrittenFloat(text))
            return false;
        take(text, '-');
        auto const whole = takeDigits(text);
        if (whole.empty() || (whole.size() > 1 && whole.front() == '0'))
            return false;
        if (take(text, '.') && takeDigits(text).empty())
            return false;
        if (take(text, 'e'))
        {
            take(text, '-');
            if (takeDigits(text).empty())
                return false;
        }
        return text.empty();
    }

    /// Reads a decimal number.
    ///
    /// Uses strtod() because the standard library of the WebAssembly build has no std::from_chars() for
    /// floats. strtod() expects the decimal point of the locale, so the text gets that one.
    double readDecimal(std::string text, FloatWidth width)
    {
        if (auto const point = text.find('.'); point != std::string::npos)
            text.replace(point, 1, std::localeconv()->decimal_point);
        return width == FloatWidth::F32 ? static_cast<double>(std::strtof(text.c_str(), nullptr))
                                        : std::strtod(text.c_str(), nullptr);
    }

    /// @return The number as d.ddde±xx, with the fewest digits that read back equal.
    std::string shortestScientific(double value, FloatWidth width)
    {
        auto buffer = std::array<char, 32> {};
        auto* const first = buffer.data();
        auto* const last = first + buffer.size();
        auto const written =
            width == FloatWidth::F32
                ? std::to_chars(first, last, static_cast<float>(value), std::chars_format::scientific)
                : std::to_chars(first, last, value, std::chars_format::scientific);
        return { first, written.ptr };
    }

    /// Reads the exponent that std::to_chars() wrote, with its sign.
    int exponentOf(std::string_view text)
    {
        take(text, '+');
        auto exponent = 0;
        auto const* const first = text.data();
        std::from_chars(first, first + text.size(), exponent);
        return exponent;
    }
} // namespace

std::optional<Decoded> decodeUtf8(std::string_view text) noexcept
{
    auto const lead = uint32_t { static_cast<uint8_t>(text.front()) };
    for (auto const& form: Utf8Forms)
    {
        if ((lead & form.mask) != form.lead)
            continue;
        if (text.size() < form.length)
            return std::nullopt;
        auto character = static_cast<char32_t>(lead & ~form.mask);
        for (auto const next: text.substr(1, form.length - 1))
        {
            auto const byte = uint32_t { static_cast<uint8_t>(next) };
            if ((byte & ContinuationMask) != ContinuationLead)
                return std::nullopt;
            character = (character << PayloadBits) | (byte & PayloadMask);
        }
        auto const isSurrogate = character >= 0xD800 && character <= 0xDFFF;
        if (character < form.first || character > form.last || isSurrogate)
            return std::nullopt;
        return Decoded { .character = character, .length = form.length };
    }
    return std::nullopt;
}

std::string encodeUtf8(char32_t character)
{
    auto const fits = [&](Utf8Form const& form) {
        return character <= form.last;
    };
    auto const& form = *std::ranges::find_if(Utf8Forms, fits);
    auto bytes = std::string(form.length, '\0');
    for (auto& byte: bytes | std::views::drop(1) | std::views::reverse)
    {
        byte = static_cast<char>(ContinuationLead | (character & PayloadMask));
        character >>= PayloadBits;
    }
    bytes.front() = static_cast<char>(form.lead | character);
    return bytes;
}

std::string quote(std::string_view value)
{
    auto result = std::string { '"' };
    while (!value.empty())
    {
        // A tree holds valid UTF-8. Should it not, its bytes are kept, and reading reports them.
        auto const [character, length] =
            decodeUtf8(value).value_or(Decoded { .character = char32_t { 0xFFFD }, .length = 1 });
        switch (character)
        {
            case U'"': result += "\\\""; break;
            case U'\\': result += "\\\\"; break;
            case U'\n': result += "\\n"; break;
            case U'\t': result += "\\t"; break;
            case U'\r': result += "\\r"; break;
            default:
                if (isControl(character))
                    result += std::format("\\u{{{:x}}}", static_cast<uint32_t>(character));
                else
                    result += value.substr(0, length);
        }
        value.remove_prefix(length);
    }
    result += '"';
    return result;
}

std::string formatFloat(double value, FloatWidth width)
{
    if (std::isnan(value))
        return "nan";
    auto const sign = std::string_view { std::signbit(value) ? "-" : "" };
    if (std::isinf(value))
        return std::format("{}inf", sign);
    if (value == 0)
        return std::format("{}0.0", sign);

    auto const scientific = shortestScientific(std::abs(value), width);
    auto const split = scientific.find('e');
    auto digits = scientific.substr(0, split);
    std::erase(digits, '.');
    auto const exponent = exponentOf(std::string_view { scientific }.substr(split + 1));

    if (exponent < -4 || exponent >= 16)
        return std::format("{}{}{}{}e{}",
                           sign,
                           digits.front(),
                           digits.size() > 1 ? "." : "",
                           std::string_view { digits }.substr(1),
                           exponent);
    if (exponent < 0)
        return std::format(
            "{}0.{}{}", sign, std::string(static_cast<std::size_t>(-exponent - 1), '0'), digits);
    auto const whole = static_cast<std::size_t>(exponent) + 1;
    if (digits.size() <= whole)
        digits.append(whole + 1 - digits.size(), '0');
    return std::format("{}{}.{}",
                       sign,
                       std::string_view { digits }.substr(0, whole),
                       std::string_view { digits }.substr(whole));
}

bool isWrittenFloat(std::string_view text) noexcept
{
    return text == "nan" || text == "inf" || text == "-inf"
           || text.find_first_of(".e") != std::string_view::npos;
}

std::expected<double, FloatError> parseFloat(std::string_view text, FloatWidth width)
{
    if (text == "nan")
        return std::numeric_limits<double>::quiet_NaN();
    if (text == "inf")
        return std::numeric_limits<double>::infinity();
    if (text == "-inf")
        return -std::numeric_limits<double>::infinity();
    if (!isDecimalFloat(text))
        return std::unexpected { FloatError::Malformed };

    auto const value = readDecimal(std::string { text }, width);
    auto const isZero = text.substr(0, text.find('e')).find_first_of("123456789") == std::string_view::npos;
    if (std::isinf(value) || (value == 0 && !isZero))
        return std::unexpected { FloatError::OutOfRange };
    return value;
}

} // namespace endo::typedtree::text
