// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <new>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>

#include <isoline/api/CallError.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Extern.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <runtime/EngineConfig.hpp>
#include <runtime/Interrupts.hpp>
#include <runtime/NativeFunctions.hpp>
#include <runtime/ProgramMemory.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/Session.hpp>
#include <runtime/SessionHost.hpp>
#include <runtime/SharedRuntime.hpp>
#include <runtime/natives/Library.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

namespace
{

    /// The modules a session itself provides.
    constexpr auto RuntimeName = std::string_view { "runtime" };
    constexpr auto HostName = std::string_view { "host" };
    constexpr auto ModuleName = std::string_view { "module" };

    /// What a program calls its number, in the module `module`.
    constexpr auto NumberName = std::string_view { "number" };

    /// What a module exports its program as.
    constexpr auto MainName = std::string_view { "main" };

    /// The runtime module's `enter`: see EndingKind.
    using Enter = api::TypedCall<std::tuple<int32_t, int32_t, int32_t>(api::Ref)>;

    /// Why a cleanup did not go on that a second Ctrl-C has stopped.
    constexpr auto AbandonedByPress = std::string_view { "the cleanup was abandoned after Ctrl-C" };

    /// What users read about a trap that can happen to a correct program. The others have Isoline's message.
    struct TrapText
    {
        api::TrapCode code;    ///< The trap.
        std::string_view text; ///< What users read.
    };

    constexpr auto TrapTexts = std::array {
        TrapText { .code = api::TrapCode::CallStackExhausted, .text = "out of stack" },
        TrapText { .code = api::TrapCode::AllocationLimitExceeded, .text = "out of memory" },
    };

    /// @return What users read about @p trap.
    std::string describeTrap(api::Trap const& trap)
    {
        auto const rows = std::span { TrapTexts };
        auto const row = std::ranges::find(rows, trap.code, &TrapText::code);
        return row != rows.end() ? std::string { row->text } : api::specMessage(trap);
    }

    /// Closes the files that programs left open.
    struct CloseFiles
    {
        void operator()(natives::Library* library) const { library->files.closeAll(); }
    };

    /// The part of a session that host functions refer to, so it never moves.
    struct HostSide
    {
        HostSide(Host& outside,
                 core::IClock const& clock,
                 natives::Library* system,
                 std::optional<commands::Services> forCommands):
            host { outside },
            interrupts { host, clock },
            library { system },
            commands { std::move(forCommands) }
        {
        }

        SessionHost host; ///< Comes first, as others refer to it.
        Interrupts interrupts;
        std::string complaint; ///< Why a host function failed; empty if none did.
        /// See HostServices.
        std::function<std::string(int32_t module, int32_t mark)> describeFailure;
        RuntimeCalls calls;            ///< See HostServices.
        ShellFunctions completers;     ///< See HostServices.
        ShellFunctions shellFunctions; ///< See HostServices.
        std::vector<uint32_t> defined; ///< See HostServices.
        int lastExitCode = 0;          ///< See HostServices.
        std::string spokenError;       ///< See HostServices.
        /// See HostServices. Files stay open from one command of a prompt to the next, but not longer than
        /// the session.
        std::unique_ptr<natives::Library, CloseFiles> library;
        std::function<codegen::CommandDescription const*(int32_t module, int32_t command)> findCommand;
        std::function<codegen::TableDescription const*(int32_t module, int32_t table)> findTable;
        std::optional<commands::Services> commands;
        MadeFunction madeFunction; ///< See HostServices.
        HeldLocks heldLocks;       ///< See HostServices.
        /// Those of the first session if this one is for another thread. Changed only before anything runs.
        std::shared_ptr<Locks> locks = std::make_shared<Locks>();
        std::function<std::optional<ThreadPlace>(int32_t module, int32_t place)> findThreadPlace;
        /// As many as there are processors, with the thread of the session.
        Threads threads { std::max(std::thread::hardware_concurrency(), 1U) - 1 };
    };

    /// What a session keeps of a module, for failure messages and to run commands. There is one for each
    /// command ever typed at a prompt, so it has to be small.
    struct ModuleRecord
    {
        std::string file;
        std::string session; ///< Its name if it is a prompt command; else empty.
        std::vector<typedtree::Mark> marks;
        std::vector<codegen::CommandDescription> commands;
        std::vector<codegen::TableDescription> tables;
    };

    /// What stands at the position @p index of a list in the record of the module @p owner; null if there
    /// is nothing.
    template <typename Item>
    Item const* findIn(std::vector<ModuleRecord> const& records,
                       std::vector<Item> ModuleRecord::* list,
                       int32_t owner,
                       int32_t index)
    {
        auto const position = static_cast<uint32_t>(index);
        if (static_cast<uint32_t>(owner) >= records.size())
            return nullptr;
        auto const& items = records[static_cast<uint32_t>(owner)].*list;
        return position < items.size() ? &items[position] : nullptr;
    }

    /// What outlives a prompt command and has to be closed.
    struct OpenResources
    {
        api::Function close;            ///< Closes all of it.
        std::vector<std::string> names; ///< What the values are exported as.
    };

    std::string withoutLineEnd(std::string text)
    {
        if (text.ends_with('\n'))
            text.pop_back();
        return text;
    }

    /// What a message about a place in @p file starts with. A command typed at the prompt is in no file.
    std::string placeIn(std::string const& file, typedtree::SourceRange const& range)
    {
        return file.empty() ? std::string {} : std::format("{}:{}:{}: ", file, range.line, range.column);
    }

    /// Which bindings of a session count: see Session::definitions().
    /// @param parts The bindings.
    /// @param defined The numbers of the values that got their value.
    std::vector<typedtree::BindingId> definitionsOf(codegen::SessionParts const& parts,
                                                    std::vector<uint32_t> const& defined)
    {
        auto const isDefined = std::set(defined.begin(), defined.end());
        auto counting = std::vector<typedtree::BindingId> {};
        auto haveAllBefore = true;
        for (auto const& [index, binding]: std::views::enumerate(parts.bindings))
        {
            auto const number = static_cast<uint32_t>(index);
            auto const isValue = binding.kind == codegen::SessionBinding::Kind::Value;
            auto const counts = isValue ? isDefined.contains(number) : haveAllBefore;
            if (isValue && !counts)
                haveAllBefore = false;
            if (counts && binding.isExported)
                counting.push_back(typedtree::BindingId { number });
        }
        return counting;
    }

    /// What a module exports a function for threads as.
    std::string threadPlaceName(int32_t place)
    {
        return std::format("thread#{}", place);
    }

    /// The mark @p mark of the module @p module among @p records; null if there is none.
    typedtree::Mark const* findMark(std::vector<ModuleRecord> const& records, int32_t module, int32_t mark)
    {
        auto const number = static_cast<uint32_t>(module);
        auto const position = static_cast<uint32_t>(mark);
        return number < records.size() && position < records[number].marks.size()
                   ? &records[number].marks[position]
                   : nullptr;
    }

    /// The export @p name of @p instance if it is of the same kind as @p type, the type of an import.
    std::optional<api::Extern> exportOf(api::Instance const& instance,
                                        std::string_view name,
                                        api::ExternType const& type)
    {
        auto const found = [](auto handle) {
            return handle ? std::optional<api::Extern> { *std::move(handle) } : std::nullopt;
        };
        return std::visit(core::Overloaded {
                              [&](api::FuncType const*) { return found(instance.function(name)); },
                              [&](api::TableType const*) { return found(instance.table(name)); },
                              [&](api::MemoryType const*) { return found(instance.memory(name)); },
                              [&](api::GlobalType const*) { return found(instance.global(name)); },
                              [&](api::TagType const&) { return found(instance.tag(name)); },
                          },
                          type);
    }

    /// Whether @p module exports a program as `main`.
    bool hasMain(api::Module const& module)
    {
        auto const exports = module.exports();
        auto const main = std::ranges::find(exports, MainName, &api::ExportDescription::name);
        if (main == exports.end())
            return false;
        auto const* const type = std::get_if<api::FuncType const*>(&main->type);
        return type != nullptr && **type == api::FuncType {};
    }

    /// Why @p module could not be instantiated, for any reason but one that a program had when it ran.
    std::string describeRefusal(api::Module const& module, api::InstantiateError const& error)
    {
        return std::visit(
            core::Overloaded {
                [&](api::LinkError const& refused) {
                    auto const& import = module.imports()[refused.importIndex];
                    return std::format(
                        "'{}' of module '{}' has another type than expected", import.name, import.module);
                },
                [](api::LimitExceeded const& exceeded) { return api::describe(exceeded); },
                [](api::HostMemoryExhausted const&) { return std::string { "out of memory" }; },
                [](auto const&) { return std::string { "Isoline cannot instantiate the module" }; },
            },
            error);
    }

    /// Isoline's name for @p kind.
    api::ExecutionEngine executionEngine(EngineKind kind)
    {
        return kind == EngineKind::Compiled ? api::ExecutionEngine::Compiled
                                            : api::ExecutionEngine::Interpreter;
    }

    /// Which code a session with @p options runs.
    api::DebugCode debugCodeFor(SessionOptions const& options)
    {
        return options.debugger != nullptr ? api::DebugCode::Emitted : api::DebugCode::Omitted;
    }

    /// Keeps a value set for as long as it lives, and sets it back at the end.
    class Setting
    {
      public:
        explicit Setting(bool& flag) noexcept: _flag { &flag } { *_flag = true; }

        Setting(Setting const&) = delete;
        Setting(Setting&&) = delete;
        Setting& operator=(Setting const&) = delete;
        Setting& operator=(Setting&&) = delete;

        ~Setting() { *_flag = false; }

      private:
        bool* _flag;
    };

    /// Lets nothing that programs print get out for as long as it lives.
    class Detached
    {
      public:
        explicit Detached(SessionHost& host) noexcept: _host { &host }
        {
            _host->setMode(SessionHost::Mode::Detached);
        }

        Detached(Detached const&) = delete;
        Detached(Detached&&) = delete;
        Detached& operator=(Detached const&) = delete;
        Detached& operator=(Detached&&) = delete;

        ~Detached() { _host->setMode(SessionHost::Mode::Connected); }

      private:
        SessionHost* _host;
    };

} // namespace

/// The order of the members matters: the store refers to those before it, and is destroyed first.
struct Session::State
{
    EngineKind kind;
    /// Why the session interprets although no engine was asked for; empty if it does not.
    std::string interpretedBecause;
    api::Engine engine;
    api::ThreadPreparation thread; ///< Holds for the thread that created the session.
    std::unique_ptr<api::HeapMemoryAllocator> allocator;
    std::unique_ptr<HostSide> hostSide;
    std::unique_ptr<api::Store> store;

    std::map<std::string, api::Function, std::less<>> hostFunctions; ///< By name.
    std::optional<api::Instance> runtime; ///< The runtime module; missing only while a session is created.
    std::optional<Enter> enter;           ///< Its `enter`; the same.
    std::optional<api::TypedCall<void()>> recover; ///< Its `recover`; the same.
    std::optional<api::Function> enterKept;        ///< Its `enter_kept`; the same.
    std::optional<api::Function> takeLastWords;    ///< Its `take_last_words`; the same.
    std::map<RuntimePart, api::Instance> parts;    ///< Those that some module has needed.
    std::shared_ptr<ProgramMemory> memory;         ///< For all threads of the program. Never null.
    std::optional<api::Function> enterCopied;      ///< Its `enter_copied`.
    api::DebugCode debugCode {};                   ///< Whether a debugger can stop its programs.

    std::map<std::string, api::Instance, std::less<>> named; ///< What modules can import from, by name.
    std::vector<ModuleRecord> records;                       ///< By module number.
    /// The modules with functions that go to threads, by module number.
    std::map<int32_t, api::Instance> withThreads;
    std::optional<std::vector<typedtree::BindingId>> definitions; ///< See Session::definitions().
    std::string runningFile; ///< The file of the module that was run last; empty for a typed line.
    std::string message; ///< Of the `Error` that left the statements of the last prompt command, if one did.
    std::map<std::string, OpenResources, std::less<>> open; ///< What closes what outlives a session, by name.
    bool isRunning = false;                                 ///< Whether a program is running.

    /// Creates a session that runs programs on an engine of the kind @p kind.
    [[nodiscard]] static std::expected<std::unique_ptr<State>, std::string> create(
        EngineKind kind, SessionOptions const& options, Host& host);

    /// What the import @p import of the module with the number @p number is bound to; nothing if there is no
    /// such thing.
    [[nodiscard]] std::optional<api::Extern> resolve(api::ImportDescription const& import,
                                                     std::size_t number);

    /// Binds the imports of @p module, which is to have the number @p number.
    /// @return What they are bound to, in their order; or which one nothing provides.
    [[nodiscard]] std::expected<std::vector<api::Extern>, std::string> link(api::Module const& module,
                                                                            std::size_t number);

    /// Links and runs @p module.
    /// @param shared The same module if it is one that several sessions use, which has loaded it; else null.
    ///               Then @p module needs no bytes.
    [[nodiscard]] std::expected<Ending, std::string> run(codegen::CompiledModule module,
                                                         SharedModule const* shared);

    /// See Session::close().
    [[nodiscard]] std::expected<Ending, std::string> close(std::string_view name,
                                                           Interrupts::Presses presses);

    /// Who shows the text of an `Error` that left the top-level statements.
    enum class Messages : uint8_t
    {
        Printed, ///< Nobody else, so it goes to the host.
        Kept,    ///< The shell.
    };

    /// Runs @p program, for which everything is prepared.
    [[nodiscard]] std::expected<Ending, std::string> enterProgram(api::Function const& program,
                                                                  Messages messages);

    /// Clears a global of @p instance if it holds memory.
    /// @param name What it is exported as; anything else is ignored.
    void release(api::Instance const& instance, std::string_view name);

    /// See Session::callKept().
    [[nodiscard]] std::expected<Ending, std::string> callKept(
        api::Ref const& function,
        std::chrono::milliseconds limit,
        std::string const& arguments,
        std::function<void(ValueReader const&, api::Value const&)> const& read);

    /// Keeps a module if it has functions that go to threads.
    /// @param number Its number.
    void noteThreads(api::Instance const& instance, std::size_t number)
    {
        if (instance.function(threadPlaceName(0)))
            withThreads.emplace(static_cast<int32_t>(number), instance);
    }

    /// See HostServices::findThreadPlace.
    [[nodiscard]] std::optional<ThreadPlace> findThreadPlace(int32_t module, int32_t place) const;

    /// See Session::callCopied().
    [[nodiscard]] ThreadEnding callCopied(std::shared_ptr<ThreadFunction const> const& function,
                                          std::string const& argument);

    /// Prepares for a program: nothing of the one before counts any more.
    /// @param limit How long it may run, if there is a limit.
    /// @param presses Whether to forget the presses of Ctrl-C too.
    [[nodiscard]] std::expected<void, std::string> prepare(
        std::optional<std::chrono::milliseconds> limit = std::nullopt,
        Interrupts::Presses presses = Interrupts::Presses::Forgotten);

    /// Finds the functions of the runtime module that the host calls, and describes the types of
    /// objectForms() to it.
    /// @return Nothing, or what the runtime module lacks.
    [[nodiscard]] std::expected<void, std::string> connectRuntime();

    /// Makes an instance of a part of the runtime, if there is none yet.
    /// @return The instance; null if there cannot be one.
    [[nodiscard]] api::Instance const* connect(RuntimePart part);

    /// Turns the results of `enter` into an ending.
    [[nodiscard]] std::expected<Ending, std::string> endingOf(
        std::tuple<int32_t, int32_t, int32_t> const& results);

    /// The text of the `Error` that left the top-level statements, with its line end; empty if none did.
    [[nodiscard]] std::expected<std::string, std::string> lastWords();

    /// Calls the runtime module's `recover`, which forgets the program before.
    [[nodiscard]] std::expected<void, std::string> resetRuntime();

    /// Makes the runtime module usable again after a call that failed, and says how that ended.
    /// @param firstFile Files with this number or a larger one are closed.
    [[nodiscard]] std::expected<Ending, std::string> recoverFrom(api::CallError const& error,
                                                                 natives::Files::Handle firstFile);

    /// @return The number that the next opened file gets.
    [[nodiscard]] natives::Files::Handle nextFile() const;
};

std::expected<std::unique_ptr<Session::State>, std::string> Session::State::create(
    EngineKind kind, SessionOptions const& options, Host& host)
{
    auto const& shared = sharedRuntime(executionEngine(kind), debugCodeFor(options));
    if (!shared.module)
        return std::unexpected { std::format("cannot load the runtime module: {}",
                                             api::describe(shared.module.error())) };
    auto engine = shared.engine;
    auto const& module = shared.module;
    auto thread = engine.prepareThread();
    if (!thread)
        return std::unexpected { std::string { "cannot prepare the thread for running programs" } };

    auto allocator = std::make_unique<api::HeapMemoryAllocator>();
    auto storeOptions = api::StoreOptions {};
    storeOptions.limits = options.limits;
    storeOptions.debugger = options.debugger;
    // The main thread of a Windows program has a stack of 1 MiB, too small for the default depth of nested
    // calls.
    storeOptions.stackFit = api::StackFit::FitToThisThread;
    auto store = api::Store::create(engine, *allocator, storeOptions);
    if (!store)
        return std::unexpected { std::string { "this thread cannot run programs: its stack is too small or "
                                               "of unknown size, or there is too little memory" } };

    auto state = std::make_unique<State>(State {
        .kind = kind,
        .interpretedBecause = {},
        .engine = std::move(engine),
        .thread = *std::move(thread),
        .allocator = std::move(allocator),
        .hostSide = std::make_unique<HostSide>(host, *options.clock, options.library, options.commands),
        .store = *std::move(store),
        .hostFunctions = {},
        .runtime = std::nullopt,
        .enter = std::nullopt,
        .recover = std::nullopt,
        .enterKept = std::nullopt,
        .takeLastWords = std::nullopt,
        .parts = {},
        .memory = std::make_shared<ProgramMemory>(),
        .enterCopied = std::nullopt,
        .debugCode = debugCodeFor(options),
    });

    // The state does not move, and outlives its store and with it the host functions.
    state->hostSide->describeFailure = [known = &state->records](int32_t number, int32_t mark) {
        if (auto const check = describeRuntimeCheck(number, mark))
            return std::format("check failed during cleanup: {}\n", *check);
        // A check that does not exist becomes an error only if it ends the program: see endingOf().
        auto const* const failed = findMark(*known, number, mark);
        if (failed == nullptr)
            return std::string { "a check failed during cleanup\n" };
        return std::format("{}check failed during cleanup: {}\n",
                           placeIn(known->at(static_cast<uint32_t>(number)).file, failed->range),
                           inWords(failed->kind));
    };
    state->hostSide->findCommand = [known = &state->records](int32_t number, int32_t command) {
        return findIn(*known, &ModuleRecord::commands, number, command);
    };
    state->hostSide->findTable = [known = &state->records](int32_t number, int32_t table) {
        return findIn(*known, &ModuleRecord::tables, number, table);
    };
    state->hostSide->findThreadPlace = [known = state.get()](int32_t number, int32_t place) {
        return known->findThreadPlace(number, place);
    };
    auto const services = HostServices {
        .store = *state->store,
        .host = state->hostSide->host,
        .interrupts = state->hostSide->interrupts,
        .complaint = state->hostSide->complaint,
        .describeFailure = state->hostSide->describeFailure,
        .calls = state->hostSide->calls,
        .completers = state->hostSide->completers,
        .defined = state->hostSide->defined,
        .lastExitCode = state->hostSide->lastExitCode,
        .spokenError = state->hostSide->spokenError,
        .properties = options.properties,
        .library = options.library,
        .display = options.display,
        .shellFunctions = state->hostSide->shellFunctions,
        .findTable = state->hostSide->findTable,
        .findCommand = state->hostSide->findCommand,
        .threads = state->hostSide->threads,
        .locks = state->hostSide->locks,
        .memory = state->memory,
        .heldLocks = state->hostSide->heldLocks,
        .madeFunction = state->hostSide->madeFunction,
        .findThreadPlace = state->hostSide->findThreadPlace,
        .commands = state->hostSide->commands,
    };
    auto functions = endo::runtime::hostFunctions();
    auto const addNatives = [&](std::vector<NativeFunction> natives) {
        for (auto& native: natives)
            functions.push_back(std::move(native.function));
    };
    addNatives(pureFunctions());
    addNatives(promptNatives());
    if (options.library != nullptr)
        addNatives(systemFunctions());
    functions.insert(functions.end(), options.moreHostFunctions.begin(), options.moreHostFunctions.end());
    for (auto const& function: functions)
    {
        auto const defined = state->store->define(function.type,
                                                  options.collectGarbage == GarbageCollection::AtHostCalls
                                                      ? makeCollecting(function, services)
                                                      : function.make(services));
        if (!defined)
            return std::unexpected { std::format("cannot define the host function '{}'", function.name) };
        state->hostFunctions.emplace(function.name, *defined);
    }

    auto const imports = state->link(*module, 0);
    if (!imports)
        return std::unexpected { std::format("the runtime module: {}", imports.error()) };
    auto instance = state->store->instantiateByPosition(*module, *imports);
    if (!instance)
        return std::unexpected { std::format("the runtime module: {}",
                                             describeRefusal(*module, instance.error())) };
    auto const enter = instance->typed<std::tuple<int32_t, int32_t, int32_t>(api::Ref)>("enter");
    auto const recover = instance->typed<void()>("recover");
    if (!enter || !recover)
        return std::unexpected { std::string { "the runtime module lacks 'enter' or 'recover'" } };
    state->runtime = *std::move(instance);
    state->enter = *enter;
    state->recover = *recover;
    if (auto const connected = state->connectRuntime(); !connected)
        return std::unexpected { connected.error() };
    return state;
}

std::expected<void, std::string> Session::State::connectRuntime()
{
    auto const lacks = [](std::string_view name) {
        return std::unexpected { std::format("the runtime module lacks '{}'", name) };
    };
    auto& calls = hostSide->calls;
    for (auto const& [name, address]: {
             std::pair { std::string_view { "call_described" }, &calls.callDescribed },
             std::pair { std::string_view { "obey" }, &calls.obey },
             std::pair { std::string_view { "phase" }, &calls.phase },
         })
    {
        auto const function = runtime->function(name);
        if (!function)
            return lacks(name);
        *address = function->address();
    }
    enterKept = runtime->function("enter_kept");
    if (!enterKept)
        return lacks("enter_kept");
    takeLastWords = runtime->function("take_last_words");
    if (!takeLastWords)
        return lacks("take_last_words");

    auto const define = runtime->function("define_descriptor");
    if (!define)
        return lacks("define_descriptor");
    auto const scope = api::RootScope { *store };
    for (auto const& form: objectForms())
    {
        auto const number = [](uint8_t value) {
            return api::Value { api::I32 { value } };
        };
        auto const arguments = std::array {
            number(std::to_underlying(form.id)),
            number(std::to_underlying(form.layout)),
            number(std::to_underlying(form.kind)),
            number(form.caseNumber),
            number(form.fields),
            api::Value { makeBytes(*store, form.names) },
        };
        if (!store->call(*define, arguments, {}))
            return std::unexpected { std::format("the runtime module refuses the type '{}'", form.names) };
    }
    return {};
}

api::Instance const* Session::State::connect(RuntimePart part)
{
    if (auto const known = parts.find(part); known != parts.end())
        return &known->second;
    auto const& module = sharedPart(part, executionEngine(kind), debugCode);
    if (!module)
        return nullptr;
    auto instance = std::optional<api::Instance> {};
    if (part == RuntimePart::Memory)
    {
        // A shared memory belongs to no store, so it is imported by its name.
        auto const shared = memory->get(engine);
        if (!shared)
            return nullptr;
        auto imports = api::Imports {};
        imports.define(std::string { HostName }, "memory", *shared);
        if (auto made = store->instantiate(*module, imports))
            instance = *std::move(made);
    }
    else if (auto const imports = link(*module, 0))
    {
        if (auto made = store->instantiateByPosition(*module, *imports))
            instance = *std::move(made);
    }
    if (!instance)
        return nullptr;
    if (part == RuntimePart::Threads)
    {
        auto const call = instance->function("call_copied");
        enterCopied = instance->function("enter_copied");
        if (!call || !enterCopied)
            return nullptr;
        hostSide->calls.callCopied = call->address();
    }
    return &parts.emplace(part, *std::move(instance)).first->second;
}

std::optional<api::Extern> Session::State::resolve(api::ImportDescription const& import, std::size_t number)
{
    if (import.module == HostName)
    {
        auto const function = hostFunctions.find(import.name);
        return function != hostFunctions.end() ? std::optional<api::Extern> { function->second }
                                               : std::nullopt;
    }
    if (import.module == ModuleName)
    {
        if (import.name != NumberName)
            return std::nullopt;
        auto const constant = store->defineGlobal(
            api::GlobalType { .type = { .kind = api::ValueKind::I32 }, .mutability = api::Mutability::Const },
            api::I32 { static_cast<uint32_t>(number) });
        return constant ? std::optional<api::Extern> { *constant } : std::nullopt;
    }
    if (import.module == RuntimeName)
        return runtime ? exportOf(*runtime, import.name, import.type) : std::nullopt;
    if (auto const part = runtimePartNamed(import.module))
    {
        auto const* const instance = connect(*part);
        return instance != nullptr ? exportOf(*instance, import.name, import.type) : std::nullopt;
    }
    auto const other = named.find(import.module);
    return other != named.end() ? exportOf(other->second, import.name, import.type) : std::nullopt;
}

std::expected<std::vector<api::Extern>, std::string> Session::State::link(api::Module const& module,
                                                                          std::size_t number)
{
    auto externs = std::vector<api::Extern> {};
    externs.reserve(module.imports().size());
    for (auto const& import: module.imports())
    {
        auto const provided = resolve(import, number);
        if (!provided)
            return std::unexpected { std::format(
                "nothing provides '{}' of module '{}'", import.name, import.module) };
        externs.push_back(*provided);
    }
    return externs;
}

std::expected<Ending, std::string> Session::State::run(codegen::CompiledModule module,
                                                       SharedModule const* shared)
{
    if (isRunning)
        return std::unexpected { std::string { "another program is still running" } };
    auto const running = Setting { isRunning };
    definitions.reset();
    message.clear();

    if (named.contains(module.name)
        || std::ranges::contains(std::array { RuntimeName, HostName, ModuleName },
                                 std::string_view { module.name }))
        return std::unexpected { std::format("there is a module '{}' already", module.name) };

    // Also for a module that nothing is used of: it did not complete, so the program must not start.
    auto const missing = std::ranges::find_if(
        module.imports, [&](std::string const& import) { return !named.contains(import); });
    if (missing != module.imports.end())
        return std::unexpected { std::format("the module '{}' did not complete", *missing) };

    // The program may run for long, so its bytes go at once.
    auto const loaded = shared != nullptr ? shared->loaded(executionEngine(kind), debugCode)
                                          : engine.load(std::exchange(module.bytes, {}));
    if (!loaded)
        return std::unexpected { api::describe(loaded.error()) };
    if (!hasMain(*loaded))
        return std::unexpected { std::format("the module has no program '{}'", MainName) };

    auto const number = records.size();
    auto const imports = link(*loaded, number);
    if (!imports)
        return std::unexpected { imports.error() };

    if (auto const ready = prepare(); !ready)
        return std::unexpected { ready.error() };
    // Recorded first: a module that traps while it is linked keeps its number, since functions of it can
    // already be in use elsewhere.
    runningFile = module.file;
    module.marks.shrink_to_fit();
    module.commands.shrink_to_fit();
    module.tables.shrink_to_fit();
    records.push_back({ .file = std::move(module.file),
                        .session = module.session ? module.name : std::string {},
                        .marks = std::move(module.marks),
                        .commands = std::move(module.commands),
                        .tables = std::move(module.tables) });
    auto const instance = store->instantiateByPosition(*loaded, *imports);
    if (!instance)
    {
        // Setting up its globals can already run out of memory, which Isoline reports in either way.
        if (auto const* const failed = std::get_if<api::CallError>(&instance.error()))
            return recoverFrom(*failed, nextFile());
        auto const* const exceeded = std::get_if<api::LimitExceeded>(&instance.error());
        if (exceeded != nullptr && exceeded->limit == api::Limit::GcHeapBytes)
            return Abandoned { .reason = describeTrap(api::Trap { api::TrapCode::AllocationLimitExceeded }) };
        return std::unexpected { describeRefusal(*loaded, instance.error()) };
    }
    noteThreads(*instance, number);
    auto ending = enterProgram(instance->function(MainName).value(),
                               module.name.empty() ? Messages::Printed : Messages::Kept);
    if (module.session)
    {
        // Whatever ended the command, nothing can use them any more.
        for (auto const& value: module.session->endingValues)
            release(*instance, value);
        definitions = definitionsOf(*module.session, hostSide->defined);
        if (!module.session->closedLater.empty())
            open.emplace(module.name,
                         OpenResources { .close = instance->function(codegen::SessionCleanupName).value(),
                                         .names = std::move(module.session->closedLater) });
    }
    if (module.session || (!module.name.empty() && ending && std::holds_alternative<Completed>(*ending)))
        named.emplace(std::move(module.name), *instance);
    return ending;
}

std::expected<Ending, std::string> Session::State::enterProgram(api::Function const& program,
                                                                Messages messages)
{
    // What earlier programs opened has nothing to do with this one.
    auto const firstFile = nextFile();
    auto const results =
        enter->call(*store, api::Ref { .kind = api::RefKind::Func, .address = program.address() });
    if (!results)
    {
        // An `Error` can have left before the cleanup was stopped. Recovering forgets it.
        if (messages == Messages::Kept)
            message = withoutLineEnd(lastWords().value_or(std::string {}));
        return recoverFrom(results.error(), firstFile);
    }
    return lastWords().and_then([&](std::string words) {
        if (messages == Messages::Printed)
        {
            if (!words.empty())
                // The program is over, so it does not matter whether anybody reads this.
                static_cast<void>(hostSide->host.write(Stream::Error, words));
            return endingOf(*results);
        }
        message = withoutLineEnd(std::move(words));
        return endingOf(*results);
    });
}

void Session::State::release(api::Instance const& instance, std::string_view name)
{
    // A counted value is only a number here, so the module does it.
    if (auto const release = instance.function(codegen::releaseNameOf(name)))
    {
        [[maybe_unused]] auto const isReleased = store->call(*release, {}, {}).has_value();
        return;
    }
    auto const global = instance.global(name);
    if (!global)
        return;
    auto const scope = api::RootScope { *store };
    // Where a list can stand, null is the empty one, so another object says that there is no value. Any other
    // reference becomes null. Neither fits a number, which stays.
    auto const released = store->globalValue(runtime->global("released").value());
    if (released && store->setGlobal(*global, *released))
        return;
    auto const none =
        api::Ref { .kind = api::RefKind::Null, .heap = { .kind = isoline::binary::AbstractHeapType::None } };
    [[maybe_unused]] auto const isCleared = store->setGlobal(*global, none).has_value();
}

natives::Files::Handle Session::State::nextFile() const
{
    return hostSide->library ? hostSide->library->files.nextHandle() : 0;
}

std::expected<Ending, std::string> Session::State::close(std::string_view name, Interrupts::Presses presses)
{
    if (isRunning)
        return std::unexpected { std::string { "another program is still running" } };
    message.clear();
    // Also if nothing is open, as the next one can count from here.
    if (presses == Interrupts::Presses::Forgotten)
        hostSide->interrupts.startProgram();
    auto const found = open.find(name);
    if (found == open.end())
        return Completed {};
    // Whatever happens, nothing is closed twice.
    auto const closing = open.extract(found);
    if (presses == Interrupts::Presses::Counted && hostSide->interrupts.isCleanupAbandoned())
        return Abandoned { .reason = std::string { AbandonedByPress } };
    auto const running = Setting { isRunning };
    if (auto const ready = prepare(std::nullopt, presses); !ready)
        return std::unexpected { ready.error() };
    return enterProgram(closing.mapped().close, Messages::Kept);
}

std::expected<void, std::string> Session::State::prepare(std::optional<std::chrono::milliseconds> limit,
                                                         Interrupts::Presses presses)
{
    // Faulty code can have left a cleanup open, although its program ended without a trap.
    return resetRuntime().transform([this, limit, presses] {
        hostSide->interrupts.startProgram(limit, presses);
        hostSide->complaint.clear();
        hostSide->spokenError.clear();
        hostSide->defined.clear();
        message.clear();
    });
}

std::expected<Ending, std::string> Session::State::callKept(
    api::Ref const& function,
    std::chrono::milliseconds limit,
    std::string const& arguments,
    std::function<void(ValueReader const&, api::Value const&)> const& read)
{
    auto const running = Setting { isRunning };
    if (auto const ready = prepare(limit); !ready)
        return std::unexpected { ready.error() };
    // What was opened at the prompt has nothing to do with this call.
    auto const firstFile = nextFile();

    auto const scope = api::RootScope { *store };
    try
    {
        auto results = std::array {
            api::Value { api::I32 {} },
            api::Value { api::I32 {} },
            api::Value { api::I32 {} },
            api::Value { api::Ref {} },
        };
        auto const called =
            store->call(*enterKept,
                        std::array { api::Value { function }, api::Value { makeBytes(*store, arguments) } },
                        results);
        if (!called)
            return recoverFrom(called.error(), firstFile);
        auto const number = [&](std::size_t index) {
            return static_cast<int32_t>(std::get<api::I32>(results.at(index)).bits);
        };
        auto ending = endingOf({ number(0), number(1), number(2) });
        if (ending && std::holds_alternative<Completed>(*ending))
            read(ValueReader { *store }, results[3]);
        return ending;
    }
    catch (std::bad_alloc const&)
    {
        return Abandoned { .reason = describeTrap(api::Trap { api::TrapCode::AllocationLimitExceeded }) };
    }
    catch (ValueMisuse const& misuse)
    {
        return std::unexpected { std::string { misuse.what() } };
    }
}

namespace
{
    /// Whether the text of an `Error` only repeats what a command has written already.
    /// @param message The text, as the runtime module makes it: the place, if it is in a file, and the
    /// message.
    /// @param file The file; empty for a typed line.
    /// @param spoken What the command has written; empty if nothing.
    bool isTold(std::string_view message, std::string_view file, std::string_view spoken)
    {
        if (spoken.empty() || !message.ends_with(spoken))
            return false;
        auto place = message.substr(0, message.size() - spoken.size());
        if (file.empty())
            return place.empty();
        // The file, a line and a column. Anything more is what the user has put in front.
        constexpr auto End = std::string_view { ": " };
        if (!place.starts_with(file) || !place.ends_with(End))
            return false;
        place.remove_prefix(file.size());
        place.remove_suffix(std::min(place.size(), End.size()));
        return std::ranges::count(place, ':') == 2
               && place.find_first_not_of(":0123456789") == std::string_view::npos;
    }
} // namespace

std::expected<Ending, std::string> Session::State::endingOf(
    std::tuple<int32_t, int32_t, int32_t> const& results)
{
    auto const [ending, first, second] = results;
    switch (static_cast<EndingKind>(ending))
    {
        case EndingKind::Returned: return Completed {};
        case EndingKind::Failure: {
            if (auto const check = describeRuntimeCheck(first, second))
                return RuntimeFailure { .message = std::string { *check } };
            auto const* const mark = findMark(records, first, second);
            if (mark == nullptr)
                return std::unexpected { std::format(
                    "the program failed at mark {} of module {}, which does not exist",
                    static_cast<uint32_t>(second),
                    static_cast<uint32_t>(first)) };
            return Failure {
                .file = records[static_cast<uint32_t>(first)].file,
                .session = records[static_cast<uint32_t>(first)].session,
                .kind = mark->kind,
                .range = mark->range,
            };
        }
        case EndingKind::Failed: {
            auto const& spoken = hostSide->spokenError;
            auto const hasSpoken = isTold(message, runningFile, spoken);
            return Failed { .code = first, .message = std::exchange(message, {}), .hasSpoken = hasSpoken };
        }
        case EndingKind::Exit: return Exited { .code = first };
        case EndingKind::Cancelled:
            switch (hostSide->interrupts.reason())
            {
                case Interrupts::Reason::Limit: return LimitReached {};
                case Interrupts::Reason::NobodyReads: return NobodyReads {};
                case Interrupts::Reason::None:
                case Interrupts::Reason::Press: break;
            }
            return Cancelled {};
        case EndingKind::Foreign: break;
    }
    return std::unexpected { std::string { "the program threw an exception of its own" } };
}

std::expected<std::string, std::string> Session::State::lastWords()
{
    auto const scope = api::RootScope { *store };
    auto results = std::array { api::Value { api::Ref {} } };
    if (!store->call(*takeLastWords, {}, results))
        return std::unexpected { std::string { "the runtime module does not say why the program failed" } };
    auto const text = std::get<api::Ref>(results.front());
    if (text.kind == api::RefKind::Null)
        return std::string {};
    return readText(*store, text).value_or(std::string {});
}

std::expected<void, std::string> Session::State::resetRuntime()
{
    if (!recover->call(*store))
        return std::unexpected { std::string { "the runtime module cannot be made usable again" } };
    return {};
}

std::expected<Ending, std::string> Session::State::recoverFrom(api::CallError const& error,
                                                               natives::Files::Handle firstFile)
{
    // Nobody else gives them back, and those who wait for one have to learn it.
    hostSide->locks->breakFrom(hostSide->heldLocks);
    // No cleanup has run, so nobody else closes them.
    if (hostSide->library)
        hostSide->library->files.closeFrom(firstFile);
    if (auto const ready = resetRuntime(); !ready)
        return std::unexpected { ready.error() };

    return std::visit(core::Overloaded {
                          [&](api::Trap const& trap) -> std::expected<Ending, std::string> {
                              if (hostSide->interrupts.isCleanupAbandoned()
                                  && hostSide->interrupts.reason() == Interrupts::Reason::Limit)
                                  return LimitReached {};
                              if (hostSide->interrupts.isCleanupAbandoned())
                                  return Abandoned { .reason = std::string { AbandonedByPress } };
                              return Abandoned { .reason = describeTrap(trap) };
                          },
                          [&](api::HostFailure const&) -> std::expected<Ending, std::string> {
                              return std::unexpected { hostSide->complaint.empty() ? "a host function failed"
                                                                                   : hostSide->complaint };
                          },
                          [](auto const&) -> std::expected<Ending, std::string> {
                              return std::unexpected { std::string { "Isoline cannot run the program" } };
                          },
                      },
                      error.detail);
}

std::optional<ThreadPlace> Session::State::findThreadPlace(int32_t module, int32_t place) const
{
    auto const found = withThreads.find(module);
    if (found == withThreads.end())
        return std::nullopt;
    auto const name = threadPlaceName(place);
    auto const make = found->second.function(name);
    auto const kinds = found->second.global(name + "#kinds");
    if (!make || !kinds)
        return std::nullopt;
    auto const value = store->globalValue(*kinds);
    if (!value)
        return std::nullopt;
    return ThreadPlace { .make = *make, .kinds = *value };
}

ThreadEnding Session::State::callCopied(std::shared_ptr<ThreadFunction const> const& function,
                                        std::string const& argument)
{
    auto const wrong = [](std::string complaint) {
        return ThreadEnding { .kind = EndingKind::Foreign, .complaint = std::move(complaint) };
    };
    auto const failed = [&](api::CallError const& error) {
        auto const firstFile = nextFile();
        auto const* const trap = std::get_if<api::Trap>(&error.detail);
        auto const ending = recoverFrom(error, firstFile);
        if (trap != nullptr)
            return ThreadEnding { .kind = EndingKind::Foreign, .trap = trap->code };
        return wrong(ending ? "a thread ended in an unknown way" : ending.error());
    };
    auto const running = Setting { isRunning };
    if (auto const ready = prepare(); !ready)
        return wrong(ready.error());
    auto const scope = api::RootScope { *store };
    try
    {
        auto const place = findThreadPlace(function->module, function->place);
        if (!place)
            return wrong("a thread does not have the function that it is to run");
        auto& made = hostSide->madeFunction;
        if (made.function != function)
        {
            auto value = std::array { api::Value { api::Ref {} } };
            auto const called = store->call(
                place->make, std::array { api::Value { makeBytes(*store, function->held) } }, value);
            if (!called && std::holds_alternative<api::UncaughtException>(called.error().detail))
            {
                std::ignore = resetRuntime();
                return ThreadEnding { .kind = EndingKind::Cancelled };
            }
            if (!called)
                return failed(called.error());
            auto kept = store->own(std::get<api::Ref>(value[0]));
            if (!kept)
                throw std::bad_alloc {};
            made = { .function = function, .value = *std::move(kept) };
        }
        auto results = std::array {
            api::Value { api::I32 {} },
            api::Value { api::I32 {} },
            api::Value { api::I32 {} },
            api::Value { api::Ref {} },
        };
        auto const callee = made.value->ref();
        if (auto const called = store->call(*enterCopied,
                                            std::array { api::Value { callee },
                                                         api::Value { makeBytes(*store, argument) },
                                                         place->kinds },
                                            results);
            !called)
            return failed(called.error());
        auto const number = [&](std::size_t index) {
            return static_cast<int32_t>(std::get<api::I32>(results.at(index)).bits);
        };
        auto ending = ThreadEnding { .kind = static_cast<EndingKind>(number(0)),
                                     .first = number(1),
                                     .second = number(2) };
        if (ending.kind == EndingKind::Returned)
            ending.result = readText(*store, std::get<api::Ref>(results[3])).value_or(std::string {});
        return ending;
    }
    catch (std::bad_alloc const&)
    {
        return ThreadEnding { .kind = EndingKind::Foreign, .trap = api::TrapCode::AllocationLimitExceeded };
    }
}

ThreadEnding Session::callCopied(std::shared_ptr<ThreadFunction const> const& function,
                                 std::string const& argument)
{
    return _state->callCopied(function, argument);
}

/// The surroundings of a session on another thread: what it prints goes to those of the first one, and Ctrl-C
/// is what stops the call.
class ThreadHost final: public Host
{
  public:
    explicit ThreadHost(SessionHost& host): _host { host } {}

    /// To be called before each call.
    /// @param isStopped See ThreadWorker::call(). Outlives the call.
    void begin(std::atomic<bool> const& isStopped) noexcept { _isStopped = &isStopped; }

    [[nodiscard]] platform::WriteResult write(Stream stream, std::string_view text) noexcept override
    {
        return _host.write(stream, text);
    }

    [[nodiscard]] platform::WriteResult flush() noexcept override { return _host.flush(); }

    [[nodiscard]] CtrlC takeInterrupt() noexcept override
    {
        return _isStopped != nullptr && *_isStopped ? CtrlC::NotNeeded : CtrlC::NotPressed;
    }

  private:
    SessionHost& _host;
    std::atomic<bool> const* _isStopped = nullptr;
};

/// Runs calls with a session of its own.
class SessionWorker final: public ThreadWorker
{
  public:
    /// @param host Where to write.
    /// @param locks Those of the session that the calls come from.
    SessionWorker(SessionHost& host, std::shared_ptr<Locks> locks):
        _host { host }, _locks { std::move(locks) }
    {
    }

    /// Has to be called once before call().
    /// @param make See Session::provideThreads().
    /// @return Whether there is a session now.
    [[nodiscard]] bool start(std::function<std::expected<ThreadSession, std::string>(Host&)> const& make)
    {
        auto session = make(_host);
        if (!session)
            return false;
        _session.emplace(*std::move(session));
        // Nothing has made a lock yet: modules cannot.
        _session->session._state->hostSide->locks = _locks;
        return true;
    }

    [[nodiscard]] ThreadEnding call(std::shared_ptr<ThreadFunction const> const& function,
                                    std::string const& argument,
                                    std::atomic<bool> const& isStopped) override
    {
        _host.begin(isStopped);
        return _session->session.callCopied(function, argument);
    }

  private:
    ThreadHost _host;
    std::shared_ptr<Locks> _locks;
    std::optional<ThreadSession> _session;
};

void Session::provideThreads(std::function<std::expected<ThreadSession, std::string>(Host&)> make)
{
    _state->hostSide->threads.provideWorkers(
        [makeSession = std::move(make),
         &outside = _state->hostSide->host,
         locks = _state->hostSide->locks]() -> std::unique_ptr<ThreadWorker> {
            auto worker = std::make_unique<SessionWorker>(outside, locks);
            if (!worker->start(makeSession))
                return nullptr;
            return worker;
        });
}

std::shared_ptr<ProgramMemory> const& Session::memory() const noexcept
{
    return _state->memory;
}

void Session::useMemory(std::shared_ptr<ProgramMemory> memory) noexcept
{
    _state->memory = std::move(memory);
}

Session::Session(std::unique_ptr<State> state) noexcept: _state { std::move(state) }
{
}

Session::Session(Session&& other) noexcept = default;
Session& Session::operator=(Session&& other) noexcept = default;
Session::~Session() = default;

std::expected<Session, std::string> Session::create(SessionOptions const& options, Host& host)
{
    auto const asSession = [](std::unique_ptr<State> state) {
        return Session { std::move(state) };
    };
    try
    {
        if (options.debugger != nullptr)
            return State::create(EngineKind::Interpreter, options, host).transform(asSession);
        if (options.engine)
            return State::create(*options.engine, options, host).transform(asSession);
        return State::create(EngineKind::Compiled, options, host)
            .or_else([&](std::string const& reason) {
                return State::create(EngineKind::Interpreter, options, host).transform([&](auto state) {
                    state->interpretedBecause = reason;
                    return state;
                });
            })
            .transform(asSession);
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { std::string { "out of memory" } };
    }
}

std::expected<Ending, std::string> Session::run(codegen::CompiledModule module)
{
    auto const file = module.file;
    return _state->run(std::move(module), nullptr).transform_error([&](std::string const& error) {
        // A command typed at the prompt is in no file.
        return file.empty() ? error : std::format("{}: {}", file, error);
    });
}

std::optional<std::span<typedtree::BindingId const>> Session::definitions() const noexcept
{
    return _state->definitions.transform(
        [](auto const& numbers) { return std::span<typedtree::BindingId const> { numbers }; });
}

std::string const& Session::droppedMessage() const noexcept
{
    return _state->message;
}

void Session::release(std::span<DefinitionName const> definitions)
{
    for (auto const& [session, name]: definitions)
    {
        auto const found = _state->named.find(session);
        if (found == _state->named.end() || !typedtree::isSessionName(session))
            continue;
        auto const exported = codegen::plainExportName(name);
        // Without its value, a resource would never be closed.
        auto const open = _state->open.find(session);
        if (open != _state->open.end() && std::ranges::contains(open->second.names, exported))
            continue;
        _state->release(found->second, exported);
    }
}

void Session::setLastExitCode(int code) noexcept
{
    _state->hostSide->lastExitCode = code;
}

void Session::setTerminal(commands::TerminalProperties terminal) noexcept
{
    if (auto& services = _state->hostSide->commands)
        services->terminal = std::move(terminal);
}

bool Session::isLoaded(std::string_view name) const
{
    return _state->named.contains(name);
}

std::expected<Ending, std::string> Session::close(std::string_view name, Interrupts::Presses presses)
{
    return _state->close(name, presses);
}

ShellFunctions const& Session::shellFunctions() const noexcept
{
    return _state->hostSide->shellFunctions;
}

void Session::setShellFunctions(ShellFunctions functions) noexcept
{
    _state->hostSide->shellFunctions = std::move(functions);
}

std::expected<Ending, std::string> Session::run(SharedModule const& module)
{
    auto const& compiled = module.compiled();
    // All but the bytes.
    auto description = codegen::CompiledModule {
        .name = compiled.name,
        .file = compiled.file,
        .imports = compiled.imports,
        .bytes = {},
        .positions = {},
        .localNames = {},
        .marks = compiled.marks,
        .commands = compiled.commands,
        .tables = compiled.tables,
        .session = compiled.session,
    };
    return _state->run(std::move(description), &module).transform_error([&](std::string const& error) {
        return std::format("{}: {}", compiled.file, error);
    });
}

ShellFunctions const& Session::completers() const noexcept
{
    return _state->hostSide->completers;
}

void Session::setCompleters(ShellFunctions functions) noexcept
{
    _state->hostSide->completers = std::move(functions);
}

DebugAccess Session::debugAccess() const
{
    // The runtime module is a part of endo, so it has them.
    auto const& runtime = *_state->runtime;
    return { .kind = runtime.function("debugged_kind").value(),
             .text = runtime.function("debugged_text").value(),
             .fields = runtime.function("debugged_fields").value(),
             .countdown = runtime.global("countdown").value(),
             .askEverywhere = runtime.global("ask_everywhere").value(),
             .beginLook = runtime.function("begin_look").value(),
             .endLook = runtime.function("end_look").value(),
             .readMemory =
                 [state = _state.get()](uint32_t address, std::span<std::byte> into) {
                     auto const shared = state->memory->get(state->engine);
                     return shared && shared->read(address, into).has_value();
                 },
             .counted = [state = _state.get()]() -> std::optional<CountedFunctions> {
                 auto const* const heap = state->connect(RuntimePart::Heap);
                 auto const keep = heap != nullptr ? heap->function("keep") : std::nullopt;
                 auto const release = heap != nullptr ? heap->function("release") : std::nullopt;
                 auto const* const module = state->connect(RuntimePart::Counted);
                 auto const collected = module != nullptr ? module->function("collected") : std::nullopt;
                 if (!keep || !release || !collected)
                     return std::nullopt;
                 return CountedFunctions { .keep = *keep, .release = *release, .collected = *collected };
             } };
}

std::expected<api::Instance, std::string> Session::instantiateBeside(SharedModule const& module)
{
    auto& state = *_state;
    auto const& loaded = module.loaded(executionEngine(state.kind), state.debugCode);
    if (!loaded)
        return std::unexpected { api::describe(loaded.error()) };
    auto const number = state.records.size();
    auto const imports = state.link(*loaded, number);
    if (!imports)
        return std::unexpected { imports.error() };
    auto const& compiled = module.compiled();
    state.records.push_back({ .file = compiled.file,
                              .session = {},
                              .marks = compiled.marks,
                              .commands = compiled.commands,
                              .tables = compiled.tables });
    auto instance = state.store->instantiateByPosition(*loaded, *imports);
    if (!instance)
        return std::unexpected { std::holds_alternative<api::CallError>(instance.error())
                                     ? std::string { "out of memory" }
                                     : describeRefusal(*loaded, instance.error()) };
    state.noteThreads(*instance, number);
    return *std::move(instance);
}

std::string Session::reasonOf(api::CallError const& error) const
{
    constexpr auto TooLong = std::string_view { "it takes too long" };
    auto const& state = *_state;
    if (state.hostSide->interrupts.reason() != Interrupts::Reason::None)
        return std::string { TooLong };
    if (auto const* const trap = std::get_if<api::Trap>(&error.detail))
        return trap->code == api::TrapCode::StepLimitExceeded ? std::string { TooLong } : describeTrap(*trap);
    auto const* const thrown = std::get_if<api::UncaughtException>(&error.detail);
    if (thrown == nullptr)
        return state.hostSide->complaint.empty() ? "Isoline cannot run it" : state.hostSide->complaint;
    if (thrown->tag == state.runtime->tag("cancelled").value().address())
        return std::string { TooLong };
    if (thrown->tag != state.runtime->tag("failure").value().address() || thrown->payload.size() != 2)
        return "it ended without a value";
    auto const number = [&](std::size_t index) {
        auto const* const value = std::get_if<api::I32>(&thrown->payload[index]);
        return value != nullptr ? static_cast<int32_t>(value->bits) : -1;
    };
    if (auto const check = describeRuntimeCheck(number(0), number(1)))
        return std::format("check failed: {}", *check);
    auto const* const mark = findMark(state.records, number(0), number(1));
    return mark != nullptr ? std::format("check failed: {}", inWords(mark->kind)) : "a check failed";
}

void Session::undisturbed(std::chrono::milliseconds limit, std::function<void()> const& look)
{
    auto& side = *_state->hostSide;
    auto const interrupts = side.interrupts;
    auto complaint = std::exchange(side.complaint, {});
    side.interrupts.startProgram(limit);
    look();
    side.interrupts = interrupts;
    side.complaint = std::move(complaint);
}

api::OwnedRoot const* Session::completer(std::string_view command) const
{
    auto const& completers = _state->hostSide->completers;
    auto const found = completers.find(command);
    return found != completers.end() ? found->second.get() : nullptr;
}

std::expected<Session::KeptEnding, std::string> Session::callKept(
    api::OwnedRoot const& function,
    std::chrono::milliseconds limit,
    std::string const& arguments,
    std::function<void(ValueReader const&, api::Value const&)> const& read)
{
    auto& host = _state->hostSide->host;
    if (_state->isRunning)
        return std::unexpected { std::string { "another program is still running" } };
    auto const detached = Detached { host };
    return _state->callKept(function.ref(), limit, arguments, read).transform([&](Ending const& ending) {
        return KeptEnding { .ending = ending, .errors = host.errors() };
    });
}

std::expected<void, std::string> Session::fillFreedObjects()
{
    auto const* const heap = _state->connect(RuntimePart::Heap);
    // After so few objects, it looks for circles.
    for (auto const& [name, value]:
         { std::pair { "fills", uint32_t { 1 } }, { "least", 32 }, { "limit", 32 } })
    {
        auto const global = heap != nullptr ? heap->global(name) : std::nullopt;
        if (!global || !_state->store->setGlobal(*global, api::Value { api::I32 { value } }))
            return std::unexpected { std::format("the '{}' of counted values cannot be set", name) };
    }
    return {};
}

std::expected<uint32_t, std::string> Session::countedObjects()
{
    auto const found = _state->parts.find(RuntimePart::Heap);
    if (found == _state->parts.end())
        return 0;
    auto const sweep = found->second.function("sweep");
    auto const collect = found->second.function("collect");
    auto const objects = found->second.global("objects");
    if (!sweep || !collect || !objects)
        return std::unexpected { std::string { "the module for counted values lacks something" } };
    if (!_state->store->call(*collect, {}, {}))
        return std::unexpected { std::string { "circles of counted values cannot be found" } };
    auto rest = std::array { api::Value { api::I32 { 1 } } };
    while (std::get<api::I32>(rest[0]).bits != 0)
        if (!_state->store->call(*sweep, std::array { api::Value { api::I32 { 100'000 } } }, rest))
            return std::unexpected { std::string { "counted values cannot be freed" } };
    auto const value = _state->store->globalValue(*objects);
    if (!value)
        return std::unexpected { std::string { "counted values cannot be counted" } };
    return std::get<api::I32>(*value).bits;
}

EngineKind Session::engine() const noexcept
{
    return _state->kind;
}

std::string_view Session::interpretedBecause() const noexcept
{
    return _state->interpretedBecause;
}

} // namespace endo::runtime
