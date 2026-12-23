// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <frontend/check/NumberText.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::NumberClass;
    using typedtree::Primitive;

    /// How many bytes or milliseconds each unit has, in the order of syntax::Unit.
    constexpr auto UnitFactors = std::to_array<uint64_t>(
        { 1, 1ULL << 10U, 1ULL << 20U, 1ULL << 30U, 1ULL << 40U, 1, 1000, 60'000, 3'600'000 });
    static_assert(UnitFactors.size() == syntax::UnitInfos.size());

    /// How the digits of a number are to be read.
    struct Radix
    {
        std::string_view prefix; ///< What stands in front of them, in lower case.
        int base;                ///< The base.
        unsigned bitsPerDigit;   ///< How many bits a digit has; 0 if that is no whole number.

        /// How many digits fit in 32 bits.
        [[nodiscard]] constexpr std::size_t digitsPerStep() const { return 32 / bitsPerDigit; }
    };

    constexpr auto Radices = std::to_array<Radix>({
        { .prefix = "0x", .base = 16, .bitsPerDigit = 4 },
        { .prefix = "0o", .base = 8, .bitsPerDigit = 3 },
        { .prefix = "0b", .base = 2, .bitsPerDigit = 1 },
    });

    /// A whole number, taken apart.
    struct WholeNumber
    {
        bool isNegative = false;           ///< Whether there is a `-` in front.
        std::optional<uint64_t> magnitude; ///< The number without it; none if it is larger than that.
    };

    /// @return The base of a number without its sign, and how many characters show it.
    [[nodiscard]] Radix radixOf(std::string_view digits)
    {
        for (auto const& radix: Radices)
            if (digits.size() > 1 && digits.front() == '0'
                && (digits[1] == radix.prefix[1] || digits[1] == radix.prefix[1] - 'a' + 'A'))
                return radix;
        return { .prefix = {}, .base = 10, .bitsPerDigit = 0 };
    }

    [[nodiscard]] WholeNumber wholeNumber(std::string_view text)
    {
        auto result = WholeNumber { .isNegative = text.starts_with('-'), .magnitude = {} };
        if (result.isNegative)
            text.remove_prefix(1);
        auto const radix = radixOf(text);
        text.remove_prefix(radix.prefix.size());
        auto value = uint64_t { 0 };
        if (std::from_chars(text.data(), text.data() + text.size(), value, radix.base).ec == std::errc {})
            result.magnitude = value;
        return result;
    }

    /// @return The largest magnitude of a signed 64-bit number with this sign.
    [[nodiscard]] uint64_t largestSigned(unsigned bits, bool isNegative)
    {
        auto const beyond = uint64_t { 1 } << (bits - 1);
        return isNegative ? beyond : beyond - 1;
    }

    /// @return The same text for equal numbers; `-0.0` equals `0.0`.
    template <typename Float>
    [[nodiscard]] std::string floatKey(Float value)
    {
        return std::format("{}", value == Float { 0 } ? Float { 0 } : value);
    }

    /// @return The same text for equal whole numbers.
    [[nodiscard]] std::string wholeKey(std::string_view text, uint64_t factor)
    {
        auto const number = wholeNumber(text);
        auto const sign = std::string_view { number.isNegative && number.magnitude != 0 ? "-" : "" };
        if (number.magnitude)
            return std::format("{}{}", sign, *number.magnitude * factor);
        if (number.isNegative)
            text.remove_prefix(1);
        auto const base = radixOf(text);
        text.remove_prefix(base.prefix.size());
        text.remove_prefix(std::min(text.find_first_not_of('0'), text.size()));
        auto digits = std::string { text };
        for (auto& digit: digits)
            if (digit >= 'A' && digit <= 'F')
                digit = static_cast<char>(digit - 'A' + 'a');
        return std::format("{}{}{}", sign, base.prefix, digits);
    }
} // namespace

NumberForm formOf(std::string_view text)
{
    if (text.starts_with('-'))
        text.remove_prefix(1);
    return radixOf(text).prefix.empty() && text.find_first_of(".eE") != std::string_view::npos
               ? NumberForm::Fraction
               : NumberForm::Whole;
}

bool fits(std::string_view text, Primitive type)
{
    auto const& info = primitiveInfo(type);
    if (info.numberClass == NumberClass::BigInt)
        return true;
    if (info.numberClass == NumberClass::Float)
    {
        auto const terminated = std::string { text };
        return type == Primitive::F32 ? std::isfinite(std::strtof(terminated.c_str(), nullptr))
                                      : std::isfinite(std::strtod(terminated.c_str(), nullptr));
    }

    auto const number = wholeNumber(text);
    if (!number.magnitude)
        return false;
    if (info.numberClass == NumberClass::Signed)
        return *number.magnitude <= largestSigned(info.bits, number.isNegative);
    auto const largest = std::numeric_limits<uint64_t>::max()
                         >> static_cast<unsigned>(std::numeric_limits<uint64_t>::digits - info.bits);
    return *number.magnitude <= largest && (!number.isNegative || *number.magnitude == 0);
}

bool fits(std::string_view text, syntax::Unit unit)
{
    constexpr auto Bits = 64U;
    auto const factor = UnitFactors.at(std::to_underlying(unit));
    if (formOf(text) == NumberForm::Fraction)
    {
        auto const beyond = static_cast<double>(largestSigned(Bits, true));
        return std::abs(std::strtod(std::string { text }.c_str(), nullptr)) * static_cast<double>(factor)
               < beyond;
    }
    auto const number = wholeNumber(text);
    return number.magnitude && *number.magnitude <= largestSigned(Bits, number.isNegative) / factor;
}

std::string decimalOf(std::string_view text)
{
    auto const isNegative = text.starts_with('-');
    if (isNegative)
        text.remove_prefix(1);
    auto const radix = radixOf(text);
    text.remove_prefix(radix.prefix.size());
    auto digits = std::string {};
    if (radix.prefix.empty())
    {
        digits = std::string { text.substr(std::min(text.find_first_not_of('0'), text.size())) };
    }
    else
    {
        // Groups of nine digits, the lowest first. As many characters as fit in 32 bits are added at once:
        // each step goes through all groups, so a `bigint` of very many digits still takes a while.
        constexpr auto GroupLimit = uint64_t { 1'000'000'000 };
        auto groups = std::vector<uint64_t> {};
        while (!text.empty())
        {
            // The first characters are those that are left over, so that all other steps are full.
            auto const count = ((text.size() - 1) % radix.digitsPerStep()) + 1;
            auto const factor = uint64_t { 1 } << (count * radix.bitsPerDigit);
            auto carry = uint64_t { 0 };
            auto const step = text.substr(0, count);
            std::from_chars(step.data(), step.data() + step.size(), carry, radix.base);
            text.remove_prefix(count);
            for (auto& group: groups)
            {
                auto const value = (group * factor) + carry;
                group = value % GroupLimit;
                carry = value / GroupLimit;
            }
            // What is left over can be larger than a group.
            while (carry > 0)
            {
                groups.push_back(carry % GroupLimit);
                carry /= GroupLimit;
            }
        }
        for (auto const group: groups | std::views::reverse)
            digits += digits.empty() ? std::format("{}", group) : std::format("{:09}", group);
    }
    if (digits.empty())
        return "0";
    return isNegative ? "-" + digits : digits;
}

double floatOf(std::string_view text, Primitive type)
{
    auto const terminated = formOf(text) == NumberForm::Whole ? decimalOf(text) : std::string { text };
    return type == Primitive::F32 ? static_cast<double>(std::strtof(terminated.c_str(), nullptr))
                                  : std::strtod(terminated.c_str(), nullptr);
}

int64_t amountOf(std::string_view text, syntax::Unit unit)
{
    auto const factor = UnitFactors.at(std::to_underlying(unit));
    if (formOf(text) == NumberForm::Fraction)
        return std::llround(std::strtod(std::string { text }.c_str(), nullptr) * static_cast<double>(factor));
    auto const number = wholeNumber(text);
    // Without a sign first, since the smallest number has no positive counterpart.
    auto const amount = number.magnitude.value_or(0) * factor;
    return static_cast<int64_t>(number.isNegative ? uint64_t { 0 } - amount : amount);
}

std::string valueKey(std::string_view text, Primitive type)
{
    if (primitiveInfo(type).numberClass != NumberClass::Float)
        return wholeKey(text, 1);
    auto const terminated = std::string { text };
    return type == Primitive::F32 ? floatKey(std::strtof(terminated.c_str(), nullptr))
                                  : floatKey(std::strtod(terminated.c_str(), nullptr));
}

std::string valueKey(std::string_view text, syntax::Unit unit)
{
    auto const factor = UnitFactors.at(std::to_underlying(unit));
    if (formOf(text) == NumberForm::Whole)
        return wholeKey(text, factor);
    return floatKey(std::strtod(std::string { text }.c_str(), nullptr) * static_cast<double>(factor));
}

} // namespace endo::frontend
