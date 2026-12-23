// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>

#include <isoline/api/Roots.hpp>
#include <runtime/PromptFunctions.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/ShellProperties.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

namespace
{
    constexpr auto I32 = api::ValueType { .kind = api::ValueKind::I32 };
    constexpr auto I64 = api::ValueType { .kind = api::ValueKind::I64 };

    constexpr auto LastExitCodeName = std::string_view { "prompt_last_exit_code" };
    constexpr auto SetNumberName = std::string_view { "prompt_set_number" };
    constexpr auto SetTextName = std::string_view { "prompt_set_text" };
    constexpr auto GetNumberName = std::string_view { "prompt_get_number" };
    constexpr auto GetTextName = std::string_view { "prompt_get_text" };

    using Outcome = std::expected<void, api::Abrupt>;

    std::string textIn(HostServices const& services, api::Value const& value)
    {
        return readText(services.store, std::get<api::Ref>(value)).value_or(std::string {});
    }

    /// The value that a number of the kind @p kind stands for.
    PropertyValue valueOf(PropertyNumber kind, uint64_t bits)
    {
        switch (kind)
        {
            case PropertyNumber::Bool: return bits != 0;
            case PropertyNumber::Integer: return static_cast<int64_t>(bits);
            case PropertyNumber::Case: break;
        }
        return PropertyCase { static_cast<uint32_t>(bits) };
    }

    /// The number of the kind @p kind that stands for @p value; nothing if it is of another kind.
    std::optional<uint64_t> numberOf(PropertyNumber kind, PropertyValue const& value)
    {
        auto const only = [&](PropertyNumber its, uint64_t bits) {
            return its == kind ? std::optional { bits } : std::nullopt;
        };
        return std::visit(
            core::Overloaded {
                [&](bool flag) { return only(PropertyNumber::Bool, flag ? 1 : 0); },
                [&](int64_t number) { return only(PropertyNumber::Integer, static_cast<uint64_t>(number)); },
                [&](PropertyCase const& it) { return only(PropertyNumber::Case, it.number); },
                [](std::string const&) { return std::optional<uint64_t> {}; },
            },
            value);
    }

    Outcome set(HostServices const& services,
                std::string_view function,
                std::string const& name,
                PropertyValue const& value)
    {
        if (services.properties == nullptr || !services.properties->set(name, value))
            return hostFailure(services, function, "there is no property '" + name + "' of this type");
        return {};
    }

    std::optional<PropertyValue> get(HostServices const& services, std::string const& name)
    {
        return services.properties != nullptr ? services.properties->get(name) : std::nullopt;
    }

    Outcome lastExitCode(HostServices const& services,
                         std::span<api::Value const> /*args*/,
                         std::span<api::Value> results)
    {
        results[0] = api::I64 { static_cast<uint64_t>(int64_t { services.lastExitCode }) };
        return {};
    }

    Outcome setNumber(HostServices const& services,
                      std::span<api::Value const> args,
                      std::span<api::Value> /*results*/)
    {
        auto const kind = static_cast<PropertyNumber>(std::get<api::I32>(args[1]).bits);
        return set(services,
                   SetNumberName,
                   textIn(services, args[0]),
                   valueOf(kind, std::get<api::I64>(args[2]).bits));
    }

    Outcome setText(HostServices const& services,
                    std::span<api::Value const> args,
                    std::span<api::Value> /*results*/)
    {
        return set(services, SetTextName, textIn(services, args[0]), textIn(services, args[1]));
    }

    Outcome getNumber(HostServices const& services,
                      std::span<api::Value const> args,
                      std::span<api::Value> results)
    {
        auto const name = textIn(services, args[0]);
        auto const kind = static_cast<PropertyNumber>(std::get<api::I32>(args[1]).bits);
        auto const number =
            get(services, name).and_then([&](PropertyValue const& value) { return numberOf(kind, value); });
        if (!number)
            return hostFailure(services, GetNumberName, "there is no property '" + name + "' of this type");
        results[0] = api::I64 { *number };
        return {};
    }

    Outcome getText(HostServices const& services,
                    std::span<api::Value const> args,
                    std::span<api::Value> results)
    {
        auto const name = textIn(services, args[0]);
        auto const value = get(services, name);
        auto const* const text = value ? std::get_if<std::string>(&*value) : nullptr;
        if (text == nullptr)
            return hostFailure(services, GetTextName, "there is no property '" + name + "' of this type");
        auto const array = newText(services.store, *text);
        if (!array)
            return outOfMemory();
        results[0] = *array;
        return {};
    }

    /// A host function with its type.
    HostFunction guarded(std::string_view name, api::FuncType type, GuardedFunction run)
    {
        return { .name = std::string { name },
                 .type = std::move(type),
                 .make = [name, run](HostServices services) { return makeGuarded(name, run, services); } };
    }
} // namespace

std::vector<HostFunction> promptFunctions()
{
    return {
        guarded(LastExitCodeName, { .params = {}, .results = { I64 } }, lastExitCode),
        guarded(SetNumberName, { .params = { AnyArray, I32, I64 }, .results = {} }, setNumber),
        guarded(SetTextName, { .params = { AnyArray, AnyArray }, .results = {} }, setText),
        guarded(GetNumberName, { .params = { AnyArray, I32 }, .results = { I64 } }, getNumber),
        guarded(GetTextName, { .params = { AnyArray }, .results = { AnyArray } }, getText),
    };
}

} // namespace endo::runtime
