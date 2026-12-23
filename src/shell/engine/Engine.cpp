// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>

#include <core/Overloaded.hpp>
#include <core/platform/ProcessEnvironment.hpp>

#include <algorithm>
#include <cstdlib>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <ranges>
#include <set>
#include <tuple>
#include <utility>
#include <variant>

#include <codegen/Compiler.hpp>
#include <commands/PipeSupport.hpp>
#include <runtime/Host.hpp>
#include <runtime/Interrupts.hpp>
#include <runtime/ModuleOrder.hpp>
#include <runtime/Session.hpp>
#include <runtime/natives/Library.hpp>

namespace endo::engine
{

namespace
{
    using Kind = Outcome::Kind;
    using Presses = runtime::Interrupts::Presses;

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

    /// What a call gave, or how it ended.
    template <typename Result>
    std::expected<Result, Outcome> resultOf(std::expected<runtime::CallResult<Result>, std::string> called)
    {
        if (!called)
            return std::unexpected { abandoned(called.error()) };
        if (called->value)
            return *std::move(called->value);
        auto outcome = outcomeOf(called->ending);
        // What its commands have written says more than that one of them failed.
        if (outcome.message.empty())
            outcome.message = std::move(called->errors);
        return std::unexpected { std::move(outcome) };
    }
} // namespace

struct Engine::State
{
    /// A function that a directory config has set as a property of the shell.
    struct SetFunction
    {
        std::shared_ptr<isoline::api::OwnedRoot const> own;      ///< The one that the layer has set last.
        std::shared_ptr<isoline::api::OwnedRoot const> previous; ///< The one from before; null if none.
    };

    /// All that a layer has left behind.
    struct LayerContents
    {
        /// The names of those that can have left something open, in the order they ran.
        std::vector<std::string> sessions;
        std::vector<std::string> variables; ///< Those that they have added to the environment.
        std::map<std::string, SetFunction, std::less<>> functions; ///< By the name of the property.
    };

    /// A module that ran to its end. It does not run again, although leaving a directory config undoes what
    /// it has done to the environment.
    struct LoadedModule
    {
        std::string name;
        std::vector<std::string> imports;             ///< The names of those that it imports itself.
        std::map<std::string, std::string> variables; ///< Those that it has set, with their values.
    };

    runtime::Host* host;                             ///< Never null.
    core::platform::ProcessEnvironment* environment; ///< Never null.
    runtime::Session session;                        ///< What runs the programs.
    std::map<frontend::Layer, LayerContents> layers; ///< Higher numbers were opened later.
    std::vector<LoadedModule> loadedModules;         ///< In the order they ran, so imported ones come first.

    /// See Engine::run(), without what is different for a directory config.
    [[nodiscard]] Outcome run(typedtree::Tree const& tree,
                              std::span<typedtree::Tree const> modules,
                              frontend::Layer layer);

    /// Adds the `Error` that a program was leaving with when its cleanup ended it in another way.
    [[nodiscard]] Outcome withDroppedMessage(Outcome outcome) const;

    /// Compiles and runs the modules that are not loaded.
    /// @return Completed; or how the first one ended that did not run to its end.
    [[nodiscard]] Outcome load(std::span<typedtree::Tree const> modules);

    /// @return All variables with their values.
    [[nodiscard]] std::map<std::string, std::string> variables() const;

    /// Sets the variables again that loaded modules had set and that are missing now. One that has another
    /// value by now keeps that.
    /// @param tree Imports the modules, directly or not.
    /// @param modules Those that it needs and that may not be loaded yet.
    void restoreVariables(typedtree::Tree const& tree, std::span<typedtree::Tree const> modules);

    /// Notes what a directory config has changed.
    /// @param variablesBefore The names of the variables before it ran.
    /// @param functionsBefore The functions of properties before it ran.
    void noteChanges(LayerContents& contents,
                     std::set<std::string> const& variablesBefore,
                     runtime::ShellFunctions const& functionsBefore) const;

    /// See Engine::leave().
    /// @param presses Whether an earlier Ctrl-C counts. Afterwards it does.
    [[nodiscard]] std::vector<ClosingFailure> leave(frontend::Layer layer, Presses& presses);

    /// The same for one layer alone.
    [[nodiscard]] std::vector<ClosingFailure> leave(frontend::Layer layer)
    {
        auto presses = Presses::Forgotten;
        return leave(layer, presses);
    }
};

Outcome Engine::State::withDroppedMessage(Outcome outcome) const
{
    if (auto const& dropped = session.droppedMessage(); !dropped.empty())
        outcome.message +=
            std::format("{}it was leaving with: {}", outcome.message.empty() ? "" : "\n", dropped);
    return outcome;
}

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
    {
        auto& module = compiled[position];
        auto loaded = LoadedModule { .name = module.name, .imports = module.imports, .variables = {} };
        auto const before = variables();
        if (auto outcome = outcomeOf(session.run(std::move(module))); outcome.kind != Kind::Completed)
            return withDroppedMessage(std::move(outcome));
        // Both are sorted, by name and then by value.
        std::ranges::set_difference(
            variables(), before, std::inserter(loaded.variables, loaded.variables.end()));
        loadedModules.push_back(std::move(loaded));
    }
    return {};
}

std::map<std::string, std::string> Engine::State::variables() const
{
    auto all = std::map<std::string, std::string> {};
    for (auto& name: environment->keys())
        if (auto value = environment->get(name))
            all.emplace(std::move(name), *std::move(value));
    return all;
}

void Engine::State::restoreVariables(typedtree::Tree const& tree, std::span<typedtree::Tree const> modules)
{
    auto needed = tree.usedModules() | std::ranges::to<std::set<std::string>>();
    for (auto const& module: modules)
        needed.insert_range(module.usedModules());
    // Whoever imports a module ran after it.
    for (auto const& module: loadedModules | std::views::reverse)
        if (needed.contains(module.name))
            needed.insert_range(module.imports);

    // If several have set the same one, the last that ran counts.
    auto missing = std::map<std::string, std::string> {};
    for (auto const& module: loadedModules)
        if (needed.contains(module.name))
            for (auto const& [name, value]: module.variables)
                if (!environment->get(name))
                    missing.insert_or_assign(name, value);
    for (auto const& [name, value]: missing)
        std::ignore = environment->setAndExport(name, value);
}

Outcome Engine::State::run(typedtree::Tree const& tree,
                           std::span<typedtree::Tree const> modules,
                           frontend::Layer layer)
{
    // Compiled first: if that fails, none of its modules may run.
    auto module = codegen::compile(tree, {});
    if (!module)
        return abandoned(module.error().message);
    // Those that run now can already need them.
    if (layer != frontend::Layer::Prompt)
        restoreVariables(tree, modules);
    if (auto loaded = load(modules); loaded.kind != Kind::Completed)
        return loaded;
    auto const canStayOpen = module->session && !module->session->closedLater.empty();
    auto outcome = outcomeOf(session.run(*std::move(module)));
    outcome.counted = session.definitions().transform(
        [](auto const& numbers) { return numbers | std::ranges::to<std::vector>(); });
    if (canStayOpen && outcome.counted)
        layers[layer].sessions.emplace_back(tree.moduleName());
    return withDroppedMessage(std::move(outcome));
}

void Engine::State::noteChanges(LayerContents& contents,
                                std::set<std::string> const& variablesBefore,
                                runtime::ShellFunctions const& functionsBefore) const
{
    std::ranges::copy_if(environment->keys(),
                         std::back_inserter(contents.variables),
                         [&](std::string const& name) { return !variablesBefore.contains(name); });
    for (auto const& [name, function]: session.shellFunctions())
    {
        auto const before = functionsBefore.find(name);
        auto const previous = before != functionsBefore.end() ? before->second : nullptr;
        if (function == previous)
            continue;
        // If the layer had set it already, what was there before that counts.
        auto const [entry, isNew] =
            contents.functions.try_emplace(name, SetFunction { .own = function, .previous = previous });
        if (!isNew)
            entry->second.own = function;
    }
}

std::vector<ClosingFailure> Engine::State::leave(frontend::Layer layer, Presses& presses)
{
    auto const found = layers.find(layer);
    if (found == layers.end())
        return {};
    // Taken out first, so that nothing is closed twice.
    auto const contents = std::move(layers.extract(found).mapped());
    auto failures = std::vector<ClosingFailure> {};
    for (auto const& name: contents.sessions | std::views::reverse)
    {
        auto outcome = withDroppedMessage(outcomeOf(session.close(name, presses)));
        presses = Presses::Counted;
        auto failure = ClosingFailure { .message = std::move(outcome.message), .place = outcome.place };
        // Once it is abandoned, all the rest is for the same reason.
        if (!failure.message.empty() && !std::ranges::contains(failures, failure))
            failures.push_back(std::move(failure));
    }
    for (auto const& name: contents.variables)
        std::ignore = environment->unset(name);

    auto functions = session.shellFunctions();
    for (auto const& [name, change]: contents.functions)
    {
        auto const current = functions.find(name);
        // One that was set since then stays.
        if (current == functions.end() || current->second != change.own)
            continue;
        if (change.previous)
            current->second = change.previous;
        else
            functions.erase(current);
    }
    session.setShellFunctions(std::move(functions));
    return failures;
}

std::expected<Engine, std::string> Engine::create(Surroundings const& surroundings)
{
    commands::ignoreClosedPipes();
    auto options = runtime::SessionOptions {};
    options.library = &surroundings.library;
    options.commands.emplace(surroundings.services);
    options.properties = surroundings.properties;
    options.display = surroundings.display;
    return runtime::Session::create(options, surroundings.host).transform([&](runtime::Session session) {
        return Engine { std::make_unique<State>(State { .host = &surroundings.host,
                                                        .environment = &surroundings.services.environment,
                                                        .session = std::move(session),
                                                        .layers = {},
                                                        .loadedModules = {} }) };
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
    auto const functionsBefore = isConfig ? _state->session.shellFunctions() : runtime::ShellFunctions {};
    auto outcome = _state->run(tree, modules, layer);
    if (isConfig)
        _state->noteChanges(_state->layers[layer], before, functionsBefore);
    if (isConfig && outcome.kind != Kind::Completed)
    {
        outcome.closing = _state->leave(layer);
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

void Engine::release(std::span<frontend::ReleasedDefinition const> definitions)
{
    _state->session.release(definitions | std::views::transform([](frontend::ReleasedDefinition const& each) {
                                return runtime::DefinitionName { .session = each.session, .name = each.name };
                            })
                            | std::ranges::to<std::vector>());
}

std::expected<std::vector<Completion>, Outcome> Engine::complete(std::string_view command,
                                                                 std::vector<std::string> const& arguments,
                                                                 std::string const& prefix,
                                                                 std::chrono::milliseconds limit)
{
    auto const* const function = _state->session.completer(command);
    if (function == nullptr)
        return {};
    return resultOf(_state->session.call<std::vector<runtime::natives::Completion>>(
                        *function, limit, arguments, prefix))
        .transform([](std::vector<runtime::natives::Completion> const& found) {
            return found | std::views::transform([](runtime::natives::Completion const& each) {
                       return Completion { .text = each.text,
                                           .description = each.description,
                                           .detail = each.detail };
                   })
                   | std::ranges::to<std::vector>();
        });
}

std::expected<std::optional<std::string>, Outcome> Engine::callProperty(std::string_view name,
                                                                        std::chrono::milliseconds limit)
{
    auto const& functions = _state->session.shellFunctions();
    auto const found = functions.find(name);
    if (found == functions.end())
        return std::nullopt;
    // Keeps the function, whatever the call does.
    auto const function = found->second;
    return resultOf(_state->session.call<std::string>(*function, limit)).transform([](std::string text) {
        return std::optional { std::move(text) };
    });
}

std::vector<ClosingFailure> Engine::leave(frontend::Layer layer)
{
    return _state->leave(layer);
}

std::vector<ClosingFailure> Engine::leaveAll()
{
    auto failures = std::vector<ClosingFailure> {};
    auto presses = Presses::Forgotten;
    while (!_state->layers.empty())
        for (auto& failure: _state->leave(_state->layers.rbegin()->first, presses))
            if (!std::ranges::contains(failures, failure))
                failures.push_back(std::move(failure));
    return failures;
}

} // namespace endo::engine
