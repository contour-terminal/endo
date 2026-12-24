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
#include <frontend/catalogue/Catalogue.hpp>
#include <program/EmbeddedLibrary.hpp>
#include <program/Program.hpp>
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

    /// See commands::Services::explainMissing. For functions of the user, the front end gives a warning.
    std::string explainFunction(std::string_view name)
    {
        auto const* const function = frontend::Catalogue::builtIn().findFunction(name);
        return function == nullptr || function->arity == 0
                   ? std::string {}
                   : std::format(", but it is a function: write | ({})", name);
    }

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
                                     .message = std::format("check failed: {}", inWords(failure.kind)),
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

    /// The functions of properties or commands that a directory config has set or removed.
    class FunctionChanges
    {
      public:
        /// A function in the place of another one.
        struct Change
        {
            runtime::ShellFunctions::mapped_type own; ///< The one that the layer has set last; null if it
                                                      ///< has removed it, as a preset does.
            runtime::ShellFunctions::mapped_type previous; ///< The one from before; null if there was none.
        };

        /// Notes what differs. If the layer had changed a function already, the one from before that counts.
        void note(runtime::ShellFunctions const& before, runtime::ShellFunctions const& after)
        {
            for (auto const& [name, function]: after)
                note(name, functionIn(before, name), function);
            for (auto const& [name, function]: before)
                if (!after.contains(name))
                    note(name, function, nullptr);
        }

        /// Takes the functions of the layer back, and puts those in their place that it had replaced or
        /// removed. One that was set since then stays.
        /// @param functions Those of now.
        /// @param taken Called for each function that is taken back, with its name and its Change.
        /// @return Those that are left.
        [[nodiscard]] runtime::ShellFunctions undoneIn(
            runtime::ShellFunctions functions,
            std::function<void(std::string const&, Change const&)> const& taken = {}) const
        {
            for (auto const& [name, change]: _changes)
            {
                if (functionIn(functions, name) != change.own)
                    continue;
                if (change.previous)
                    functions.insert_or_assign(name, change.previous);
                else
                    functions.erase(name);
                if (taken)
                    taken(name, change);
            }
            return functions;
        }

      private:
        /// @return The function of a name; null if there is none.
        [[nodiscard]] static runtime::ShellFunctions::mapped_type functionIn(
            runtime::ShellFunctions const& functions, std::string const& name)
        {
            auto const found = functions.find(name);
            return found != functions.end() ? found->second : nullptr;
        }

        /// Notes one function, if it differs. Null stands for none.
        void note(std::string const& name,
                  runtime::ShellFunctions::mapped_type const& previous,
                  runtime::ShellFunctions::mapped_type const& own)
        {
            if (own == previous)
                return;
            auto const [change, isNew] =
                _changes.try_emplace(name, Change { .own = own, .previous = previous });
            if (!isNew)
                change->second.own = own;
        }

        std::map<std::string, Change, std::less<>> _changes; ///< By the name of the property or command.
    };

    /// What a directory config can change, as it was before.
    struct Before
    {
        std::set<std::string> variables; ///< The names of the variables.
        runtime::ShellFunctions functions;
        runtime::ShellFunctions completers;
    };
} // namespace

struct Engine::State
{
    /// All that a layer has left behind.
    struct LayerContents
    {
        /// The names of those that can have left something open, in the order they ran.
        std::vector<std::string> sessions;
        std::vector<std::string> variables; ///< Those that they have added to the environment.
        FunctionChanges functions;          ///< Those of properties.
        FunctionChanges completers;         ///< Those that complete the arguments of commands.
    };

    /// A module that ran to its end. It does not run again, although leaving a directory config undoes what
    /// it has done to the environment.
    struct LoadedModule
    {
        std::string name;
        std::vector<std::string> imports;             ///< The names of those that it imports itself.
        std::map<std::string, std::string> variables; ///< Those that it has set, with their values.
        /// Those of them that leaving a layer has unset. They are set again when the module is needed again.
        std::map<std::string, std::string> undone;
        runtime::ShellFunctions completers; ///< Those that it has set, by command.
        /// Those of them that leaving a layer has taken back, with what is in their place now.
        std::map<std::string, FunctionChanges::Change> undoneCompleters;
    };

    runtime::Host* host;                             ///< Never null.
    core::platform::ProcessEnvironment* environment; ///< Never null.
    runtime::Session session;                        ///< What runs the programs.
    std::map<frontend::Layer, LayerContents> layers; ///< Higher numbers were opened later.
    std::vector<LoadedModule> loadedModules;         ///< In the order they ran, so imported ones come first.
    int lastExitCode = 0;                            ///< `$?`.

    /// See Engine::run(), without what is different for a directory config.
    [[nodiscard]] Outcome run(typedtree::Tree const& tree,
                              std::span<typedtree::Tree const> modules,
                              frontend::Layer layer);

    /// Adds the `Error` that a program was leaving with when its cleanup ended it in another way.
    [[nodiscard]] Outcome withDroppedMessage(Outcome outcome) const;

    /// Compiles and runs the modules that are not loaded, and prepares the variables of those that are.
    /// @param tree What needs the modules.
    /// @return Completed; or how the first one ended that did not run to its end.
    [[nodiscard]] Outcome load(typedtree::Tree const& tree, std::span<typedtree::Tree const> modules);

    /// Runs the modules of the library that compiled modules use and that are not loaded.
    /// @return As load().
    [[nodiscard]] Outcome loadLibrary(std::span<codegen::CompiledModule const> users);

    /// @return All variables with their values.
    [[nodiscard]] std::map<std::string, std::string> variables() const;

    /// Undoes for modules that are needed now what leaving a layer has done: sets their variables again and
    /// the functions that complete arguments. Whatever somebody else has changed since then stays. Afterwards
    /// it is forgotten, so what the user changes later stays as well.
    /// @param tree Imports the modules, directly or not.
    /// @param modules Those that it needs and that may not be loaded yet.
    void restoreModules(typedtree::Tree const& tree, std::span<typedtree::Tree const> modules);

    /// Unsets variables, and remembers for the modules those that they had set.
    /// @param names The variables.
    void undoVariables(std::span<std::string const> names);

    /// Takes back the functions that complete arguments, and remembers for the modules those that they had
    /// set.
    /// @param changes Those of a layer.
    void undoCompleters(FunctionChanges const& changes);

    /// Notes what a directory config has changed.
    void noteChanges(LayerContents& contents, Before const& before) const;

    /// @return What there is now.
    [[nodiscard]] Before current() const;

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

Outcome Engine::State::loadLibrary(std::span<codegen::CompiledModule const> users)
{
    auto const library = program::libraryOf(users, program::EmbeddedLibrary::instance());
    if (!library)
        return abandoned(library.error());
    for (auto const& module: *library)
        if (!session.isLoaded(module->compiled().name))
            if (auto outcome = outcomeOf(session.run(*module)); outcome.kind != Kind::Completed)
                return outcome;
    return {};
}

Outcome Engine::State::withDroppedMessage(Outcome outcome) const
{
    if (auto const& dropped = session.droppedMessage(); !dropped.empty())
        outcome.message +=
            std::format("{}it was leaving with: {}", outcome.message.empty() ? "" : "\n", dropped);
    return outcome;
}

Outcome Engine::State::load(typedtree::Tree const& tree, std::span<typedtree::Tree const> modules)
{
    auto const isLoaded = [this](std::string_view name) {
        return session.isLoaded(name);
    };
    auto compiled = std::vector<codegen::CompiledModule> {};
    for (auto const& needed: modules)
    {
        if (isLoaded(needed.moduleName()))
            continue;
        auto module = codegen::compile(needed, {});
        if (!module)
            return abandoned(std::format("{}: {}", needed.fileName(), module.error().message));
        compiled.push_back(*std::move(module));
    }
    if (auto library = loadLibrary(compiled); library.kind != Kind::Completed)
        return library;
    auto const order = runtime::initialisationOrder(compiled, isLoaded);
    if (!order)
        return abandoned(order.error());
    // Those that run now can already need them.
    restoreModules(tree, modules);
    for (auto const position: *order)
    {
        auto& module = compiled[position];
        auto loaded = LoadedModule { .name = module.name,
                                     .imports = module.imports,
                                     .variables = {},
                                     .undone = {},
                                     .completers = {},
                                     .undoneCompleters = {} };
        auto const before = variables();
        auto const completersBefore = session.completers();
        if (auto outcome = outcomeOf(session.run(std::move(module))); outcome.kind != Kind::Completed)
            return withDroppedMessage(std::move(outcome));
        // Both are sorted, by name and then by value.
        std::ranges::set_difference(
            variables(), before, std::inserter(loaded.variables, loaded.variables.end()));
        std::ranges::set_difference(session.completers(),
                                    completersBefore,
                                    std::inserter(loaded.completers, loaded.completers.end()));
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

void Engine::State::restoreModules(typedtree::Tree const& tree, std::span<typedtree::Tree const> modules)
{
    auto needed = tree.usedModules() | std::ranges::to<std::set<std::string>>();
    for (auto const& module: modules)
        needed.insert_range(module.usedModules());
    // Whoever imports a module ran after it.
    for (auto const& module: loadedModules | std::views::reverse)
        if (needed.contains(module.name))
            needed.insert_range(module.imports);

    // If several have set the same one, the last that ran counts.
    auto undone = std::map<std::string, std::string> {};
    for (auto const& module: loadedModules)
        if (needed.contains(module.name))
            for (auto const& [name, value]: module.undone)
                undone.insert_or_assign(name, value);
    for (auto const& [name, value]: undone)
    {
        if (!environment->get(name))
            std::ignore = environment->setAndExport(name, value);
        for (auto& module: loadedModules)
            module.undone.erase(name);
    }

    auto completers = session.completers();
    auto undoneCompleters = std::map<std::string, FunctionChanges::Change> {};
    for (auto const& module: loadedModules)
        if (needed.contains(module.name))
            for (auto const& [command, change]: module.undoneCompleters)
                undoneCompleters.insert_or_assign(command, change);
    for (auto const& [command, change]: undoneCompleters)
    {
        auto const found = completers.find(command);
        if ((found != completers.end() ? found->second : nullptr) == change.previous)
            completers.insert_or_assign(command, change.own);
        for (auto& module: loadedModules)
            module.undoneCompleters.erase(command);
    }
    if (!undoneCompleters.empty())
        session.setCompleters(std::move(completers));
}

void Engine::State::undoCompleters(FunctionChanges const& changes)
{
    session.setCompleters(changes.undoneIn(
        session.completers(), [&](std::string const& command, FunctionChanges::Change const& change) {
            for (auto& module: loadedModules)
                if (auto const set = module.completers.find(command); set != module.completers.end())
                    module.undoneCompleters.insert_or_assign(
                        command, FunctionChanges::Change { .own = set->second, .previous = change.previous });
        }));
}

void Engine::State::undoVariables(std::span<std::string const> names)
{
    for (auto const& name: names)
    {
        // One that is gone already was unset by somebody else, who meant it.
        if (environment->get(name))
            for (auto& module: loadedModules)
                if (auto const set = module.variables.find(name); set != module.variables.end())
                    module.undone.insert_or_assign(name, set->second);
        std::ignore = environment->unset(name);
    }
}

Outcome Engine::State::run(typedtree::Tree const& tree,
                           std::span<typedtree::Tree const> modules,
                           frontend::Layer layer)
{
    // Compiled first: if that fails, none of its modules may run.
    auto module = codegen::compile(tree, {});
    if (!module)
        return abandoned(module.error().message);
    if (auto library = loadLibrary({ &*module, 1 }); library.kind != Kind::Completed)
        return library;
    if (auto loaded = load(tree, modules); loaded.kind != Kind::Completed)
        return loaded;
    auto const canStayOpen = module->session && !module->session->closedLater.empty();
    auto outcome = outcomeOf(session.run(*std::move(module)));
    outcome.counted = session.definitions().transform(
        [](auto const& numbers) { return numbers | std::ranges::to<std::vector>(); });
    if (canStayOpen && outcome.counted)
        layers[layer].sessions.emplace_back(tree.moduleName());
    return withDroppedMessage(std::move(outcome));
}

Before Engine::State::current() const
{
    return { .variables = environment->keys() | std::ranges::to<std::set>(),
             .functions = session.shellFunctions(),
             .completers = session.completers() };
}

void Engine::State::noteChanges(LayerContents& contents, Before const& before) const
{
    std::ranges::copy_if(environment->keys(),
                         std::back_inserter(contents.variables),
                         [&](std::string const& name) { return !before.variables.contains(name); });
    contents.functions.note(before.functions, session.shellFunctions());
    contents.completers.note(before.completers, session.completers());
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
    undoVariables(contents.variables);
    session.setShellFunctions(contents.functions.undoneIn(session.shellFunctions()));
    undoCompleters(contents.completers);
    return failures;
}

std::expected<Engine, std::string> Engine::create(Surroundings const& surroundings)
{
    commands::ignoreClosedPipes();
    auto options = runtime::SessionOptions {};
    options.library = &surroundings.library;
    options.commands.emplace(surroundings.services);
    if (!options.commands->explainMissing)
        options.commands->explainMissing = explainFunction;
    options.properties = surroundings.properties;
    options.display = surroundings.display;
    return runtime::Session::create(options, surroundings.host).transform([&](runtime::Session session) {
        return Engine { std::make_unique<State>(State { .host = &surroundings.host,
                                                        .environment = &surroundings.services.environment,
                                                        .session = std::move(session),
                                                        .layers = {},
                                                        .loadedModules = {},
                                                        .lastExitCode = 0 }) };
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
    auto const before = isConfig ? _state->current() : Before {};
    auto outcome = _state->run(tree, modules, layer);
    if (isConfig)
        _state->noteChanges(_state->layers[layer], before);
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
    _state->lastExitCode = code;
    _state->session.setLastExitCode(code);
}

void Engine::setTerminal(commands::TerminalProperties terminal) noexcept
{
    _state->session.setTerminal(std::move(terminal));
}

int Engine::lastExitCode() const noexcept
{
    return _state->lastExitCode;
}

void Engine::release(std::span<frontend::ReleasedDefinition const> definitions)
{
    _state->session.release(definitions | std::views::transform([](frontend::ReleasedDefinition const& each) {
                                return runtime::DefinitionName { .session = each.session, .name = each.name };
                            })
                            | std::ranges::to<std::vector>());
}

bool Engine::completes(std::string_view command) const
{
    return _state->session.completer(command) != nullptr;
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

std::shared_ptr<void const> Engine::functionOf(std::string_view property) const
{
    auto const& functions = _state->session.shellFunctions();
    auto const found = functions.find(property);
    return found != functions.end() ? found->second : nullptr;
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
