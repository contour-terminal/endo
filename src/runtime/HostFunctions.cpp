// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstdint>
#include <exception>
#include <format>
#include <new>
#include <optional>
#include <ranges>
#include <utility>
#include <variant>

#include <isoline/api/Roots.hpp>
#include <runtime/BigintFunctions.hpp>
#include <runtime/CommandFunctions.hpp>
#include <runtime/FloatFunctions.hpp>
#include <runtime/HostFunctions.hpp>
#include <runtime/PromptFunctions.hpp>
#include <runtime/RuntimeModule.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

namespace
{

    constexpr auto I32 = api::ValueType { .kind = api::ValueKind::I32 };

    /// The host function `poll`.
    std::shared_ptr<api::IHostFunction> makePoll(HostServices services)
    {
        return api::makeTypedHostFunction<int32_t(int32_t)>([services](int32_t phase) noexcept {
            return int32_t { std::to_underlying(
                services.interrupts.answer(static_cast<InterruptPhase>(phase))) };
        });
    }

    /// The host function `write`.
    std::shared_ptr<api::IHostFunction> makeWrite(HostServices services)
    {
        return api::makeHostFunction(
            [services](api::HostContext& /*context*/,
                       std::span<api::Value const> args,
                       std::span<api::Value> /*results*/) noexcept -> std::expected<void, api::Abrupt> {
                auto const stream = std::get<api::I32>(args[0]).bits;
                if (stream > std::to_underlying(Stream::Error))
                    return hostFailure(services, "write", std::format("there is no stream {}", stream));
                auto const text = readText(services.store, std::get<api::Ref>(args[1]));
                if (!text)
                    return hostFailure(services, "write", "the text is not an array of bytes");
                services.interrupts.noteWritten(services.host.write(static_cast<Stream>(stream), *text));
                return {};
            });
    }

    /// The host function `report_failure`.
    std::shared_ptr<api::IHostFunction> makeReportFailure(HostServices services)
    {
        return api::makeTypedHostFunction<void(int32_t, int32_t)>(
            [services](int32_t module, int32_t mark) noexcept {
                services.interrupts.noteWritten(
                    services.host.write(Stream::Error, services.describeFailure(module, mark)));
            });
    }

    /// The host function `defined`.
    std::shared_ptr<api::IHostFunction> makeDefined(HostServices services)
    {
        return api::makeTypedHostFunction<void(int32_t)>([services](int32_t binding) noexcept {
            services.defined.push_back(static_cast<uint32_t>(binding));
        });
    }

    /// See makeCollecting().
    class CollectingHostFunction final: public api::IHostFunction
    {
      public:
        /// @param function What to call.
        /// @param services The session's services.
        CollectingHostFunction(HostFunction const& function, HostServices services):
            _name { function.name },
            _canLeaveHandles { function.handles == Handles::Kept
                               || std::ranges::contains(
                                   function.type.results, api::ValueKind::Ref, &api::ValueType::kind) },
            _services { services },
            _function { function.make(services) }
        {
        }

        [[nodiscard]] std::expected<void, api::Abrupt> call(api::HostContext& context,
                                                            std::span<api::Value const> args,
                                                            std::span<api::Value> results) noexcept override
        {
            if (!_services.store.collect())
                return hostFailure(_services, _name, "collecting garbage failed");
            // A returned reference is a handle that has to outlive this call, so there is no telling it from
            // one left behind.
            if (_canLeaveHandles)
                return _function->call(context, args, results);

            auto const& handles = context.store().hostRoots();
            // The functions that the session keeps are no mistake.
            auto const& kept = _services.completers;
            auto const before = handles.used() - kept.size();
            auto outcome = [&] {
                // Releases the handles the function took and did not keep, as the end of the call would.
                auto const scope = api::RootScope { _services.store };
                return _function->call(context, args, results);
            }();
            if (auto const after = handles.used() - kept.size(); after > before)
                return hostFailure(_services, _name, std::format("handles left behind: {}", after - before));
            return outcome;
        }

      private:
        std::string _name;
        bool _canLeaveHandles;
        HostServices _services;
        std::shared_ptr<api::IHostFunction> _function;
    };

} // namespace

std::vector<HostFunction> hostFunctions()
{
    auto functions = std::vector {
        HostFunction {
            .name = "poll",
            .type = api::FuncType { .params = { I32 }, .results = { I32 } },
            .make = makePoll,
        },
        HostFunction {
            .name = "write",
            .type = api::FuncType { .params = { I32, AnyArray }, .results = {} },
            .make = makeWrite,
        },
        HostFunction {
            .name = "report_failure",
            .type = api::FuncType { .params = { I32, I32 }, .results = {} },
            .make = makeReportFailure,
        },
        HostFunction {
            .name = "defined",
            .type = api::FuncType { .params = { I32 }, .results = {} },
            .make = makeDefined,
        },
    };
    functions.append_range(floatFunctions());
    functions.append_range(bigintFunctions());
    functions.append_range(commandFunctions());
    functions.append_range(promptFunctions());
    return functions;
}

std::unexpected<api::Abrupt> hostFailure(HostServices const& services,
                                         std::string_view name,
                                         std::string_view complaint)
{
    services.complaint = std::format("host function '{}': {}", name, complaint);
    return std::unexpected { api::Abrupt { api::HostFailure { .kind = api::HostFailureKind::Embedder } } };
}

std::shared_ptr<api::IHostFunction> makeGuarded(std::string_view name,
                                                GuardedFunction run,
                                                HostServices services)
{
    return api::makeHostFunction(
        [name, run, services](api::HostContext& /*context*/,
                              std::span<api::Value const> args,
                              std::span<api::Value> results) noexcept -> std::expected<void, api::Abrupt> {
            try
            {
                return run(services, args, results);
            }
            catch (std::bad_alloc const&)
            {
                return outOfMemory();
            }
            catch (std::exception const& error)
            {
                return hostFailure(services, name, error.what());
            }
        });
}

std::unexpected<api::Abrupt> outOfMemory() noexcept
{
    return std::unexpected { api::Abrupt { api::Trap { api::TrapCode::AllocationLimitExceeded } } };
}

namespace
{
    /// The type `$string` of runtime.wat, which the store knows already, so this is only a lookup.
    std::expected<api::ArrayTypeHandle, api::DefineError> stringType(api::Store& store)
    {
        return store.defineArrayType(
            api::ArrayType { .element = { .storage = { .packed = isoline::binary::PackedType::I8 },
                                          .mutability = api::Mutability::Var } });
    }
} // namespace

std::optional<std::string> readText(api::Store& store, api::Ref const& array)
{
    auto const type = stringType(store);
    if (!type)
        return std::nullopt;
    auto const isString =
        store.matches(array,
                      api::ValueType { .kind = api::ValueKind::Ref,
                                       .nullable = isoline::binary::Nullable::No,
                                       .heap = { .kind = isoline::binary::AbstractHeapType::Concrete,
                                                 .typeIndex = type->id() } });
    auto const length = store.arrayLength(array);
    if (!isString || !*isString || !length)
        return std::nullopt;
    auto text = std::string(*length, '\0');
    if (!store.arrayReadBytes(array, 0, std::as_writable_bytes(std::span { text })))
        return std::nullopt;
    return text;
}

std::optional<api::Ref> newText(api::Store& store, std::string_view text)
{
    auto const type = stringType(store);
    if (!type || !std::in_range<uint32_t>(text.size()))
        return std::nullopt;
    auto const array = store.newArrayFromBytes(*type, std::as_bytes(std::span { text }));
    return array ? std::optional { *array } : std::nullopt;
}

std::expected<void, api::Abrupt> callBack(api::HostContext& context,
                                          api::Ref const& function,
                                          std::span<api::Value const> args,
                                          std::span<api::Value> results) noexcept
{
    if (function.kind != api::RefKind::Func)
        return std::unexpected { api::Abrupt { api::Trap { api::TrapCode::NullFunctionReference } } };
    return context.invoke(static_cast<api::FuncAddr>(function.address), args, results);
}

std::shared_ptr<api::IHostFunction> makeCollecting(HostFunction const& function, HostServices services)
{
    return std::make_shared<CollectingHostFunction>(function, services);
}

} // namespace endo::runtime
