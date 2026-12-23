// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <ranges>
#include <span>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <variant>

#include <isoline/binary/Types.hpp>
#include <runtime/FloatFunctions.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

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

    /// The float in @p value, which has its bits.
    template <typename Float>
    Float floatIn(api::Value const& value)
    {
        using Bits = std::conditional_t<std::is_same_v<Float, float>, api::F32, api::F64>;
        return std::bit_cast<Float>(std::get<Bits>(value).bits);
    }

    /// The host function `format`; @p name is its full name.
    template <typename Float>
    std::shared_ptr<api::IHostFunction> makeFormat(std::string const& name, HostServices services)
    {
        return api::makeHostFunction(
            [name, services](api::HostContext& /*context*/,
                             std::span<api::Value const> args,
                             std::span<api::Value> results) noexcept -> std::expected<void, api::Abrupt> {
                auto const text = floatText(floatIn<Float>(args[0]));
                auto const& buffer = std::get<api::Ref>(args[1]);
                for (auto const& [index, character]: std::views::enumerate(text))
                    if (!services.store.arraySet(buffer,
                                                 static_cast<uint32_t>(index),
                                                 api::I32 { static_cast<unsigned char>(character) }))
                        return hostFailure(services, name, "the text cannot be written to the array");
                results[0] = api::I32 { static_cast<uint32_t>(text.size()) };
                return {};
            });
    }

    /// The host functions for one width.
    template <typename Float>
    std::vector<HostFunction> functionsFor(std::string_view suffix, api::ValueType type)
    {
        constexpr auto I32 = api::ValueType { .kind = api::ValueKind::I32 };
        auto const operation = api::FuncType { .params = { type, type }, .results = { type } };
        auto const format = std::format("format_{}", suffix);
        return {
            HostFunction {
                .name = std::format("mod_{}", suffix),
                .type = operation,
                .make =
                    [](HostServices const&) {
                        return api::makeTypedHostFunction<Float(Float, Float)>(
                            [](Float left, Float right) noexcept { return std::fmod(left, right); });
                    },
            },
            HostFunction {
                .name = std::format("pow_{}", suffix),
                .type = operation,
                .make =
                    [](HostServices const&) {
                        return api::makeTypedHostFunction<Float(Float, Float)>(
                            [](Float base, Float exponent) noexcept { return std::pow(base, exponent); });
                    },
            },
            HostFunction {
                .name = format,
                .type = api::FuncType { .params = { type, AnyArray }, .results = { I32 } },
                .make =
                    [format](HostServices const& services) { return makeFormat<Float>(format, services); },
            },
        };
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

std::vector<HostFunction> floatFunctions()
{
    auto functions = functionsFor<float>("f32", { .kind = api::ValueKind::F32 });
    functions.append_range(functionsFor<double>("f64", { .kind = api::ValueKind::F64 }));
    return functions;
}

} // namespace endo::runtime
