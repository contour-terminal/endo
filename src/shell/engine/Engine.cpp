// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>

#include <core/Overloaded.hpp>
#include <core/platform/ProcessEnvironment.hpp>

#include <algorithm>
#include <cstdlib>
#include <format>
#include <iterator>
#include <map>
#include <ranges>
#include <set>
#include <tuple>
#include <utility>
#include <variant>

#include <codegen/Compiler.hpp>
#include <commands/PipeSupport.hpp>
#include <runtime/Host.hpp>
#include <runtime/ModuleOrder.hpp>
#include <runtime/Session.hpp>
#include <runtime/natives/Library.hpp>

namespace endo::engine
{

namespace
{
    using Kind = Outcome::Kind;

    /// `$?` after Ctrl-C.
    constexpr auto CancelledExitCode = 130;

    /// `$?` if nobody reads the output: that of a program that ended by `SIGPIPE`.
    constexpr auto NobodyReadsExitCode = 141;

    /// The outcome of what could not run, or not go on.
    Outcome abandoned(std::string reason)
    {
        return { .kind = Kind::Abandoned, .exitCode = EXIT_FAILURE, .message = std::move(reason) };
    }

    Outcome outcomeOf(runtime::Ending const& ending)
    {
        return std::visit(
            core::Overloaded {
                [](runtime::Completed const&) { return Outcome {}; },
                [](runtime::Failure const& failure) {
                    return Outcome { .kind = Kind::CheckFailed,
                                     .exitCode = EXIT_FAILURE,
                                     .message = std::format("check failed: {}", toString(failure.kind)),
                                     .place = FailurePlace { .session = failure.session,
                                                             .file = failure.file,
                                                             .range = failure.range } };
                },
                [](runtime::RuntimeFailure const& failure) {
                    return Outcome { .kind = Kind::CheckFailed,
                                     .exitCode = EXIT_FAILURE,
                                     .message = std::format("check failed: {}", failure.message) };
                },
                [](runtime::Failed const& failed) {
                    return Outcome { .kind = Kind::Failed,
                                     .exitCode = failed.code,
                                     .message = failed.hasSpoken ? std::string {} : failed.message };
                },
                [](runtime::Exited const& exited) {
                    return Outcome { .kind = Kind::Exited, .exitCode = exited.code };
                },
                [](runtime::Cancelled const&) {
                    return Outcome { .kind = Kind::Cancelled, .exitCode = CancelledExitCode };
                },
                [](runtime::NobodyReads const&) {
                    return Outcome { .kind = Kind::Cancelled, .exitCode = NobodyReadsExitCode };
                },
                [](runtime::LimitReached const&) { return abandoned("it took too long"); },
                [](runtime::Abandoned const& stopped) { return abandoned(stopped.reason); },
            },
            ending);
    }

    /// The same for what the session returns, which can also say that the compiler or the host is faulty.
    Outcome outcomeOf(std::expected<runtime::Ending, std::string> const& ending)
    {
        return ending ? outcomeOf(*ending) : abandoned(ending.error());
    }
} // namespace

struct Engine::State
{
    /// What the commands of a layer have left behind.
    struct LayerContents
    {
        /// The names of those that can have left something open, in the order they ran.
        std::vector<std::string> sessions;
        std::vector<std::string> variables; ///< Those that they have added to the environment.
    };

    runtime::Host* host;                             ///< Never null.
    core::platform::ProcessEnvironment* environment; ///< Never null.
    runtime::Session session;                        ///< What runs the programs.
    std::map<frontend::Layer, LayerContents> layers; ///< Higher numbers were opened later.

    /// See Engine::run(), without what is different for a directory config.
    [[nodiscard]] Outcome run(typedtree::Tree const& tree,
                              std::span<typedtree::Tree const> modules,
                              frontend::Layer layer);

    /// Compiles and runs the modules that are not loaded.
    /// @return Completed; or how the first one ended that did not run to its end.
    [[nodiscard]] Outcome load(std::span<typedtree::Tree const> modules);

    /// See Engine::leave().
    [[nodiscard]] Outcome leave(frontend::Layer layer);
};

Outcome Engine::State::load(std::span<typedtree::Tree const> modules)
{
    auto const isLoaded = [this](std::string_view name) {
        return session.isLoaded(name);
    };
    auto compiled = std::vector<codegen::CompiledModule> {};
    for (auto const& tree: modules)
    {
        if (isLoaded(tree.moduleName()))
            continue;
        auto module = codegen::compile(tree, {});
        if (!module)
            return abandoned(std::format("{}: {}", tree.fileName(), module.error().message));
        compiled.push_back(*std::move(module));
    }
    auto const order = runtime::initialisationOrder(compiled, isLoaded);
    if (!order)
        return abandoned(order.error());
    for (auto const position: *order)
        if (auto outcome = outcomeOf(session.run(std::move(compiled[position])));
            outcome.kind != Kind::Completed)
            return outcome;
    return {};
}

Outcome Engine::State::run(typedtree::Tree const& tree,
                           std::span<typedtree::Tree const> modules,
                           frontend::Layer layer)
{
    // Compiled first: if that fails, none of its modules may run.
    auto module = codegen::compile(tree, {});
    if (!module)
        return abandoned(module.error().message);
    if (auto loaded = load(modules); loaded.kind != Kind::Completed)
        return loaded;
    auto const canStayOpen = module->session && module->session->hasCleanup;
    auto outcome = outcomeOf(session.run(*std::move(module)));
    outcome.counted = session.definitions().transform(
        [](auto const& numbers) { return numbers | std::ranges::to<std::vector>(); });
    if (canStayOpen && outcome.counted)
        layers[layer].sessions.emplace_back(tree.moduleName());
    return outcome;
}

Outcome Engine::State::leave(frontend::Layer layer)
{
    auto const found = layers.find(layer);
    if (found == layers.end())
        return {};
    // Taken out first, so that nothing is closed twice.
    auto const contents = std::move(layers.extract(found).mapped());
    auto result = Outcome {};
    for (auto const& name: contents.sessions | std::views::reverse)
        if (auto outcome = outcomeOf(session.close(name));
            result.kind == Kind::Completed && outcome.kind != Kind::Completed)
            result = std::move(outcome);
    for (auto const& name: contents.variables)
        std::ignore = environment->unset(name);
    return result;
}

std::expected<Engine, std::string> Engine::create(Surroundings const& surroundings)
{
    commands::ignoreClosedPipes();
    auto options = runtime::SessionOptions {};
    options.library = &surroundings.library;
    options.commands.emplace(surroundings.services);
    options.properties = surroundings.properties;
    return runtime::Session::create(options, surroundings.host).transform([&](runtime::Session session) {
        return Engine { std::make_unique<State>(State { .host = &surroundings.host,
                                                        .environment = &surroundings.services.environment,
                                                        .session = std::move(session),
                                                        .layers = {} }) };
    });
}

Engine::Engine(std::unique_ptr<State> state) noexcept: _state { std::move(state) }
{
}

Engine::Engine(Engine&& other) noexcept = default;
Engine& Engine::operator=(Engine&& other) noexcept = default;
Engine::~Engine() = default;

Outcome Engine::run(typedtree::Tree const& tree,
                    std::span<typedtree::Tree const> modules,
                    frontend::Layer layer)
{
    auto const isConfig = layer != frontend::Layer::Prompt;
    auto const before =
        isConfig ? _state->environment->keys() | std::ranges::to<std::set>() : std::set<std::string> {};
    auto outcome = _state->run(tree, modules, layer);
    if (isConfig)
        std::ranges::copy_if(_state->environment->keys(),
                             std::back_inserter(_state->layers[layer].variables),
                             [&](std::string const& name) { return !before.contains(name); });
    if (isConfig && outcome.kind != Kind::Completed)
    {
        std::ignore = _state->leave(layer);
        // Its modules have run all the same, so the front end must not give them out again.
        if (outcome.counted)
            outcome.counted->clear();
    }
    setLastExitCode(outcome.exitCode);
    return outcome;
}

void Engine::forgetInterrupt()
{
    std::ignore = _state->host->takeInterrupt();
}

void Engine::setLastExitCode(int code) noexcept
{
    _state->session.setLastExitCode(code);
}

void Engine::release(std::span<frontend::ReleasedDefinition const> /*definitions*/)
{
    // The session cannot do that yet: its values stay until its end, which costs only memory.
}

std::expected<std::vector<Completion>, Outcome> Engine::complete(std::string_view command,
                                                                 std::vector<std::string> const& arguments,
                                                                 std::string const& prefix,
                                                                 std::chrono::milliseconds limit)
{
    auto const* const function = _state->session.completer(command);
    if (function == nullptr)
        return {};
    auto called =
        _state->session.call<std::vector<runtime::natives::Completion>>(*function, limit, arguments, prefix);
    if (!called)
        return std::unexpected { abandoned(called.error()) };
    if (!called->value)
    {
        auto outcome = outcomeOf(called->ending);
        // What its commands have written says more than that one of them failed.
        if (outcome.message.empty())
            outcome.message = std::move(called->errors);
        return std::unexpected { std::move(outcome) };
    }
    return *std::move(called->value) | std::views::transform([](runtime::natives::Completion& each) {
        return Completion { .text = std::move(each.text),
                            .description = std::move(each.description),
                            .detail = std::move(each.detail) };
    }) | std::ranges::to<std::vector>();
}

Outcome Engine::leave(frontend::Layer layer)
{
    return _state->leave(layer);
}

Outcome Engine::leaveAll()
{
    auto result = Outcome {};
    while (!_state->layers.empty())
        if (auto outcome = _state->leave(_state->layers.rbegin()->first);
            result.kind == Kind::Completed && outcome.kind != Kind::Completed)
            result = std::move(outcome);
    return result;
}

} // namespace endo::engine
