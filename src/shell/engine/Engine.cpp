// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>

#include <core/Overloaded.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/tui/KeyBindings.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

#include <codegen/Compiler.hpp>
#include <commands/PipeSupport.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Scheme.hpp>
#include <program/EmbeddedLibrary.hpp>
#include <program/Library.hpp>
#include <program/Program.hpp>
#include <runtime/Host.hpp>
#include <runtime/Interrupts.hpp>
#include <runtime/ModuleOrder.hpp>
#include <runtime/Session.hpp>
#include <runtime/ShellProperties.hpp>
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
        if (function == nullptr || function->arity == 0)
            return {};
        // `time sleep 1`: it takes what it runs, and nothing from a pipe.
        if (frontend::toString(function->type).starts_with("(unit -> "))
            return std::format(", but there is a function of this name: write ({} (fun () -> …))", name);
        return std::format(", but it is a function: write | ({})", name);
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
                                     .message = failed.hasSpoken ? std::string {} : failed.message,
                                     .failure = failed.message };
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

    /// Variables by their names; nothing stands for one that is not set.
    using Variables = std::map<std::string, std::optional<std::string>, std::less<>>;

    /// Properties of the shell by their names, without functions.
    using Properties = std::map<std::string, std::optional<runtime::PropertyValue>, std::less<>>;

    /// What keys do in the input line, by the names of the keys.
    using Keys = std::
        map<std::string, std::optional<std::pair<core::tui::KeyChord, core::tui::EditAction>>, std::less<>>;

    /// What a directory config has changed among things that have names, such as variables.
    /// @tparam Things They, in a map by name. An empty value there stands for none.
    template <typename Things>
    class Changes
    {
      public:
        using Thing = Things::mapped_type;

        /// A thing in the place of another one.
        struct Change
        {
            Thing own;      ///< What the layer has set last; empty if it has removed it.
            Thing previous; ///< What was there before; empty if there was nothing.
        };

        /// Notes what differs. If the layer had changed a thing already, and nobody else since then, what was
        /// there before that counts.
        void note(Things const& before, Things const& after)
        {
            for (auto const& [name, thing]: after)
                note(name, thingIn(before, name), thing);
            for (auto const& [name, thing]: before)
                if (!after.contains(name))
                    note(name, thing, Thing {});
        }

        /// Gives up what a later layer has changed again. If that is left, what was there before this layer
        /// comes back.
        /// @param later The changes of the later layer.
        void passTo(Changes& later)
        {
            std::erase_if(_changes, [&](auto const& entry) {
                auto const& [name, change] = entry;
                auto const found = later._changes.find(name);
                if (found == later._changes.end() || found->second.previous != change.own)
                    return false;
                found->second.previous = change.previous;
                return true;
            });
        }

        /// Takes back what the layer has set, and puts that in its place which it had replaced or removed.
        /// What was changed since then stays.
        /// @param things Those of now.
        /// @param taken Called for each thing that is taken back, with its name and its Change.
        /// @return Those that are left.
        [[nodiscard]] Things undoneIn(
            Things things, std::function<void(std::string const&, Change const&)> const& taken = {}) const
        {
            for (auto const& [name, change]: _changes)
            {
                if (thingIn(things, name) != change.own)
                    continue;
                if (change.previous)
                    things.insert_or_assign(name, change.previous);
                else
                    things.erase(name);
                if (taken)
                    taken(name, change);
            }
            return things;
        }

        /// @return The change of the thing with this name; null if there is none.
        [[nodiscard]] Change const* find(std::string_view name) const
        {
            auto const found = _changes.find(name);
            return found != _changes.end() ? &found->second : nullptr;
        }

      private:
        /// @return The thing of a name; empty if there is none.
        [[nodiscard]] static Thing thingIn(Things const& things, std::string const& name)
        {
            auto const found = things.find(name);
            return found != things.end() ? found->second : Thing {};
        }

        /// Notes one thing, if it differs.
        void note(std::string const& name, Thing const& previous, Thing const& own)
        {
            if (own == previous)
                return;
            auto const [change, isNew] =
                _changes.try_emplace(name, Change { .own = own, .previous = previous });
            if (isNew)
                return;
            if (change->second.own != previous)
                change->second.previous = previous;
            change->second.own = own;
        }

        std::map<std::string, Change, std::less<>> _changes; ///< By name.
    };

    using FunctionChanges = Changes<runtime::ShellFunctions>;
    using VariableChanges = Changes<Variables>;

    /// `cd` keeps these up to date, so they go with the working directory and not with a config.
    constexpr auto VariablesOfDirectory = std::to_array<std::string_view>({ "OLDPWD", "PWD" });

    /// What a directory config can change, as it was before.
    struct Before
    {
        Variables variables;
        Properties properties;
        Keys keys;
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
        VariableChanges variables;
        Changes<Properties> properties; ///< Those that are no functions.
        Changes<Keys> keys;             ///< Only a config itself changes them, as modules cannot.
        FunctionChanges functions;      ///< Those of properties.
        FunctionChanges completers;     ///< Those that complete the arguments of commands.
    };

    /// A module that ran to its end. It does not run again, although leaving a directory config undoes what
    /// it has done to the environment.
    struct LoadedModule
    {
        std::string name;
        std::vector<std::string> imports; ///< The names of those that it imports itself.
        Variables variables;              ///< Those that it has set, with their values.
        /// Those of them that leaving a layer has taken back, with what is in their place now. They are set
        /// again when the module is needed again.
        std::map<std::string, VariableChanges::Change> undone;
        runtime::ShellFunctions completers; ///< Those that it has set, by command.
        /// Those of them that leaving a layer has taken back, with what is in their place now.
        std::map<std::string, FunctionChanges::Change> undoneCompleters;
    };

    runtime::Host* host;                             ///< Never null.
    core::platform::ProcessEnvironment* environment; ///< Never null.
    runtime::ShellProperties* properties;            ///< Null if the shell has none.
    core::tui::KeyBindings* bindings;                ///< Null if there is no input line.
    runtime::Session session;                        ///< What runs the programs.
    std::map<frontend::Layer, LayerContents> layers; ///< Higher numbers were opened later.
    std::vector<LoadedModule> loadedModules;         ///< In the order they ran, so imported ones come first.
    int lastExitCode = 0;                            ///< `$?`.
    codegen::ValueMemory memory = codegen::ValueMemory::Collected; ///< See Surroundings.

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

    /// @return All variables with their values, but not those of the working directory.
    [[nodiscard]] Variables variables() const;

    /// @return All properties with their values, but no functions.
    [[nodiscard]] Properties propertyValues() const;

    /// @return All keys that do something.
    [[nodiscard]] Keys keys() const;

    /// Undoes for modules that are needed now what leaving a layer has done: sets their variables again and
    /// the functions that complete arguments. Whatever somebody else has changed since then stays. Afterwards
    /// it is forgotten, so what the user changes later stays as well.
    /// @param tree Imports the modules, directly or not.
    /// @param modules Those that it needs and that may not be loaded yet.
    void restoreModules(typedtree::Tree const& tree, std::span<typedtree::Tree const> modules);

    /// Takes variables back, and remembers for the modules those that they had set.
    /// @param changes Those of a layer.
    void undoVariables(VariableChanges const& changes);

    /// Takes properties back.
    /// @param changes Those of a layer.
    void undoProperties(Changes<Properties> const& changes) const;

    /// Takes key bindings back.
    /// @param changes Those of a layer.
    void undoKeys(Changes<Keys> const& changes) const;

    /// Compiles a line or a module.
    [[nodiscard]] std::expected<codegen::CompiledModule, codegen::CompileError> compile(
        typedtree::Tree const& tree) const;

    /// @return Where the modules of the library come from.
    [[nodiscard]] program::LibraryModules& libraryModules() const;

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

std::expected<codegen::CompiledModule, codegen::CompileError> Engine::State::compile(
    typedtree::Tree const& tree) const
{
    return memory == codegen::ValueMemory::Counted ? codegen::compileCounted(tree, {})
                                                   : codegen::compile(tree, {});
}

program::LibraryModules& Engine::State::libraryModules() const
{
    if (memory == codegen::ValueMemory::Counted)
        return program::LibraryCompiler::counted();
    return program::EmbeddedLibrary::instance();
}

Outcome Engine::State::loadLibrary(std::span<codegen::CompiledModule const> users)
{
    auto const library = program::libraryOf(users, libraryModules());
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
        auto module = compile(needed);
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

Variables Engine::State::variables() const
{
    auto all = Variables {};
    for (auto& name: environment->keys())
        if (auto value = environment->get(name); value && !std::ranges::contains(VariablesOfDirectory, name))
            all.emplace(std::move(name), std::move(value));
    return all;
}

Properties Engine::State::propertyValues() const
{
    auto all = Properties {};
    if (properties != nullptr)
        for (auto const name: properties->names())
            if (auto value = properties->get(name))
                all.emplace(name, std::move(value));
    return all;
}

Keys Engine::State::keys() const
{
    auto all = Keys {};
    if (bindings != nullptr)
        for (auto const& binding: bindings->bindings())
            all.emplace(binding.first.toString(), binding);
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
    auto undone = std::map<std::string, VariableChanges::Change> {};
    for (auto const& module: loadedModules)
        if (needed.contains(module.name))
            for (auto const& [name, change]: module.undone)
                undone.insert_or_assign(name, change);
    for (auto const& [name, change]: undone)
    {
        if (environment->get(name) == change.previous)
            std::ignore = environment->setAndExport(name, change.own.value());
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

void Engine::State::undoVariables(VariableChanges const& changes)
{
    std::ignore =
        changes.undoneIn(variables(), [&](std::string const& name, VariableChanges::Change const& change) {
            for (auto& module: loadedModules)
                if (auto const set = module.variables.find(name); set != module.variables.end())
                    module.undone.insert_or_assign(
                        name, VariableChanges::Change { .own = set->second, .previous = change.previous });
            std::ignore = change.previous ? environment->setAndExport(name, *change.previous)
                                          : environment->unset(name);
        });
}

void Engine::State::undoProperties(Changes<Properties> const& changes) const
{
    if (properties == nullptr)
        return;
    auto const wanted = changes.undoneIn(propertyValues());
    // In this order, since a preset changes those behind it.
    for (auto const name: properties->names())
        if (auto const value = wanted.find(name);
            value != wanted.end() && properties->get(name) != value->second)
            std::ignore = properties->set(name, value->second.value());
}

void Engine::State::undoKeys(Changes<Keys> const& changes) const
{
    if (bindings == nullptr)
        return;
    std::ignore = changes.undoneIn(keys(), [this](std::string const&, Changes<Keys>::Change const& change) {
        if (change.previous)
            bindings->bind(change.previous->first, change.previous->second);
        else if (change.own)
            bindings->unbind(change.own->first);
    });
}

Outcome Engine::State::run(typedtree::Tree const& tree,
                           std::span<typedtree::Tree const> modules,
                           frontend::Layer layer)
{
    // Compiled first: if that fails, none of its modules may run.
    auto module = compile(tree);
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
    return { .variables = variables(),
             .properties = propertyValues(),
             .keys = keys(),
             .functions = session.shellFunctions(),
             .completers = session.completers() };
}

void Engine::State::noteChanges(LayerContents& contents, Before const& before) const
{
    contents.variables.note(before.variables, variables());
    contents.properties.note(before.properties, propertyValues());
    contents.keys.note(before.keys, keys());
    contents.functions.note(before.functions, session.shellFunctions());
    contents.completers.note(before.completers, session.completers());
}

std::vector<ClosingFailure> Engine::State::leave(frontend::Layer layer, Presses& presses)
{
    auto const found = layers.find(layer);
    if (found == layers.end())
        return {};
    // Taken out first, so that nothing is closed twice.
    auto contents = std::move(layers.extract(found).mapped());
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
    for (auto& [number, later]: std::ranges::subrange { layers.upper_bound(layer), layers.end() })
    {
        contents.variables.passTo(later.variables);
        contents.properties.passTo(later.properties);
        contents.keys.passTo(later.keys);
        contents.functions.passTo(later.functions);
        contents.completers.passTo(later.completers);
    }
    undoVariables(contents.variables);
    undoProperties(contents.properties);
    undoKeys(contents.keys);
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
    options.commands->explainMissing = [more = surroundings.services.explainMissing](std::string_view name) {
        auto text = explainFunction(name);
        return text.empty() && more ? more(name) : text;
    };
    options.properties = surroundings.properties;
    options.display = surroundings.display;
    return runtime::Session::create(options, surroundings.host).transform([&](runtime::Session session) {
        return Engine { std::make_unique<State>(State { .host = &surroundings.host,
                                                        .environment = &surroundings.services.environment,
                                                        .properties = surroundings.properties,
                                                        .bindings = surroundings.bindings,
                                                        .session = std::move(session),
                                                        .layers = {},
                                                        .loadedModules = {},
                                                        .lastExitCode = 0,
                                                        .memory = surroundings.memory }) };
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
    outcome.reached = outcome.counted;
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

std::optional<bool> Engine::hadVariable(frontend::Layer layer, std::string_view name) const
{
    auto const contents = _state->layers.find(layer);
    if (contents == _state->layers.end())
        return std::nullopt;
    auto const* const change = contents->second.variables.find(name);
    return change != nullptr ? std::optional { change->previous.has_value() } : std::nullopt;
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
