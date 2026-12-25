// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <format>
#include <string_view>

#include <runtime/FloatText.hpp>

namespace endo::runtime
{

namespace
{
    /// From which exponent on, and up to before which, a number is written without one.
    constexpr auto LeastPlainExponent = -4;
    constexpr auto PlainExponentLimit = 16;

    /// See floatText().
    template <typename Float>
    std::string textOf(Float value)
    {
        if (std::isnan(value))
            return "nan";
        auto const sign = std::string_view { std::signbit(value) ? "-" : "" };
        if (std::isinf(value))
            return std::format("{}inf", sign);

        // Always d.ddde+xx, or de+xx.
        auto buffer = std::array<char, 32> {};
        auto const end =
            std::to_chars(
                buffer.data(), buffer.data() + buffer.size(), std::abs(value), std::chars_format::scientific)
                .ptr;
        auto const written = std::string_view { buffer.data(), end };
        auto const mark = written.find('e');
        auto digits = std::string { written.substr(0, mark) };
        std::erase(digits, '.');
        auto const exponentText = written.substr(mark + (written[mark + 1] == '+' ? 2 : 1));
        auto exponent = 0;
        std::from_chars(exponentText.data(), exponentText.data() + exponentText.size(), exponent);

        if (exponent < LeastPlainExponent || exponent >= PlainExponentLimit)
        {
            auto const point = std::string_view { digits.size() > 1 ? "." : "" };
            return std::format("{}{}{}{}e{}", sign, digits[0], point, digits.substr(1), exponent);
        }
        if (exponent < 0)
            return std::format("{}0.{:0>{}}{}", sign, "", -exponent - 1, digits);
        auto const wholeLength = static_cast<std::size_t>(exponent) + 1;
        // At least one digit after the point.
        digits.resize(std::max(digits.size(), wholeLength + 1), '0');
        return std::format("{}{}.{}", sign, digits.substr(0, wholeLength), digits.substr(wholeLength));
    }
} // namespace

std::string floatText(float value)
{
    return textOf(value);
}

std::string floatText(double value)
{
    return textOf(value);
}

} // namespace endo::runtime
