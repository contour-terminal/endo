// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace api = isoline::api;

namespace
{

/// Builds a linked list of the numbers n to 1 out of garbage-collected structs, then adds them up.
/// 100,000 cells are more than the collector lets pass without a collection.
constexpr auto SumModule = std::string_view { R"(
(module
  (type $cell (struct (field i64) (field (ref null $cell))))
  (func (export "sum") (param $n i64) (result i64)
    (local $list (ref null $cell)) (local $total i64)
    (loop $build
      (local.set $list (struct.new $cell (local.get $n) (local.get $list)))
      (local.set $n (i64.sub (local.get $n) (i64.const 1)))
      (br_if $build (i64.gt_s (local.get $n) (i64.const 0))))
    (loop $add
      (local.set $total (i64.add (local.get $total) (struct.get $cell 0 (local.get $list))))
      (local.set $list (struct.get $cell 1 (local.get $list)))
      (br_if $add (i32.eqz (ref.is_null (local.get $list)))))
    (local.get $total))
  (func (export "trap") (result i64) (unreachable)))
)" };

/// The configuration of an engine of kind @p engine. Compiled code may use only the CPU features the
/// embedder names: here, all this machine has.
/// @param engine The kind of engine.
/// @return Its configuration.
api::EngineConfig configFor(api::ExecutionEngine engine)
{
    if (engine == api::ExecutionEngine::Compiled)
        return api::EngineConfig { .features = api::compiledFeatures(),
                                   .engine = engine,
                                   .cpuFeatures = api::HostCpuFeatureProbe {}.features() };
    return api::EngineConfig { .engine = engine };
}

/// SumModule, loaded and instantiated: what each test calls into.
class SumGuest
{
  public:
    /// Loads and instantiates the module; skips the test where @p engine cannot run on this machine.
    /// @param engine The kind of engine.
    explicit SumGuest(api::ExecutionEngine engine): _engine { configFor(engine) }
    {
        auto const bytes = isoline::text::compileText(SumModule, isoline::text::TextLimits {});
        REQUIRE(bytes.has_value());

        auto const module = _engine.load(*bytes);
        if (!module && std::holds_alternative<api::EngineUnavailable>(module.error()))
            SKIP(api::describe(module.error()));
        INFO((module ? std::string {} : api::describe(module.error())));
        REQUIRE(module.has_value());
        REQUIRE(_engine.prepareThread().has_value());

        // The main thread of a Windows program has a stack of 1 MiB, too small for the default depth
        // of nested calls.
        auto options = api::StoreOptions {};
        options.stackFit = api::StackFit::FitToThisThread;
        auto store = api::Store::create(_engine, _allocator, options);
        REQUIRE(store.has_value());
        _store = std::move(*store);

        auto instance = _store->instantiate(*module, api::Imports {});
        REQUIRE(instance.has_value());
        _instance.emplace(std::move(*instance));
    }

    /// Calls the exported function @p name with @p args.
    /// @return Its result, or why the call failed.
    template <typename... Args>
    [[nodiscard]] std::expected<int64_t, api::CallError> call(std::string_view name, Args... args)
    {
        auto const function = _instance->typed<int64_t(Args...)>(name);
        REQUIRE(function.has_value());
        return function->call(*_store, args...);
    }

  private:
    api::Engine _engine;
    api::HeapMemoryAllocator _allocator;
    std::unique_ptr<api::Store> _store;
    std::optional<api::Instance> _instance;
};

} // namespace

TEST_CASE("Isoline.interpreter_runs_gc_objects")
{
    auto guest = SumGuest { api::ExecutionEngine::Interpreter };
    CHECK(guest.call("sum", int64_t { 100'000 }).value() == 5'000'050'000);
}

TEST_CASE("Isoline.compiled_code_runs_gc_objects")
{
    if (auto const best = api::bestExecutionEngine(); best.compiledUnavailable)
        SKIP(std::string { api::engineUnavailableRow(*best.compiledUnavailable).text });
    auto guest = SumGuest { api::ExecutionEngine::Compiled };
    CHECK(guest.call("sum", int64_t { 100'000 }).value() == 5'000'050'000);
}

TEST_CASE("Isoline.a_trap_is_a_value")
{
    auto guest = SumGuest { api::ExecutionEngine::Interpreter };

    auto const failed = guest.call("trap");
    REQUIRE(!failed.has_value());
    auto const* const trap = std::get_if<api::Trap>(&failed.error().detail);
    REQUIRE(trap != nullptr);
    CHECK(trap->code == api::TrapCode::Unreachable);

    CHECK(guest.call("sum", int64_t { 3 }).value() == 6);
}
