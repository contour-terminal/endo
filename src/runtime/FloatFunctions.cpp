// SPDX-License-Identifier: Apache-2.0
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <runtime/FloatFunctions.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

namespace
{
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

std::vector<HostFunction> floatFunctions()
{
    auto functions = functionsFor<float>("f32", { .kind = api::ValueKind::F32 });
    functions.append_range(functionsFor<double>("f64", { .kind = api::ValueKind::F64 }));
    return functions;
}

} // namespace endo::runtime
