// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <ranges>
#include <utility>

#include <codegen/Compiler.hpp>
#include <codegen/CountedValues.hpp>
#include <debugger/DebuggedProgram.hpp>
#include <frontend/check/Modules.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <program/EmbeddedLibrary.hpp>
#include <runtime/Session.hpp>
#include <verifier/InstalledSolver.hpp>

namespace endo::debugger
{

namespace debug = isoline::debug;

namespace
{
    /// What the few steps before and after an expression may take.
    constexpr auto BudgetAround = debug::StepBudget { .steps = 1'000 };

    /// How long an expression may take. Its code asks for that, and so does endo itself where it computes
    /// with very long numbers.
    constexpr auto PatienceForExpressions = std::chrono::seconds { 2 };

    /// How long the message of a breakpoint can be.
    constexpr auto MaxMessageLength = std::size_t { 10'000 };

    /// The kinds from this one on have users to count, see "description" in counted.wat.
    constexpr auto FirstKindWithUsers = uint32_t { 5 };

    /// The names in a path of fields such as `p.name`; none if a text is something else.
    std::vector<std::string_view> pathIn(std::string_view text)
    {
        auto const isBlank = [](char byte) {
            return byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r';
        };
        while (!text.empty() && isBlank(text.front()))
            text.remove_prefix(1);
        while (!text.empty() && isBlank(text.back()))
            text.remove_suffix(1);
        auto names = std::vector<std::string_view> {};
        for (auto const part: text | std::views::split('.'))
        {
            auto const name = std::string_view { part };
            auto const isName = !name.empty() && (name.front() < '0' || name.front() > '9')
                                && std::ranges::all_of(name, [](char byte) {
                                       return byte == '_' || (byte >= '0' && byte <= '9')
                                              || (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z')
                                              || static_cast<unsigned char>(byte) >= 0x80;
                                   });
            if (!isName)
                return {};
            names.push_back(name);
        }
        return names;
    }
} // namespace

// ---- DebugLauncher

std::expected<std::unique_ptr<IDebugSession>, std::vector<std::string>> DebugLauncher::launch(
    LaunchOptions const& options, IDebugEvents& events)
{
    auto const refused = [](std::string reason) {
        auto reasons = std::vector<std::string> {};
        reasons.push_back(std::move(reason));
        return std::unexpected { std::move(reasons) };
    };

    // Messages and frames name the file as it is written here.
    auto const path = (_surroundings.directory.currentDirectory() / options.program).lexically_normal();
    auto source = _surroundings.files.readFile(path);
    if (!source)
        return refused(std::format("{}: {}", frontend::pathForMessage(path), source.error()));
    auto sources = std::make_unique<KeptSources>(_surroundings.files, options.moduleFolders);
    sources->keep(path, *source);
    // Who ends a stopped program does not want the next line to run.
    auto& collected = program::EmbeddedLibrary::instance();
    auto const libraries = options.memory == codegen::ValueMemory::Counted
                               ? program::Libraries { program::EmbeddedLibrary::counted(), collected }
                               : program::Libraries { collected };
    // A variable is shown until its block ends, also if nobody uses it any more.
    auto program = program::compile(path,
                                    *std::move(source),
                                    *sources,
                                    libraries,
                                    frontend::DefaultEffectChecks,
                                    codegen::InterruptChecks::Everywhere,
                                    { .choice = {}, .solver = verifier::openInstalledSolver },
                                    codegen::ValueEnd::WithItsName);
    if (!program)
        return std::unexpected { program.error().diagnostics | std::views::transform(program::toLine)
                                 | std::ranges::to<std::vector>() };

    sources->close();

    // An expression can use a part of the library that the program does not.
    auto const isCounted = program->modules.back().debug.isCounted;
    auto library = program::wholeLibrary(isCounted ? program::EmbeddedLibrary::counted() : collected);
    if (!library)
        return refused(std::move(library).error());
    program->library = *std::move(library);

    // Shared modules, so that what is loaded here to find the lines is also what runs.
    auto modules = std::vector<program::LibraryModule> {};
    for (auto& module: program->modules)
        modules.push_back(std::make_shared<runtime::SharedModule const>(std::move(module)));
    program->modules.clear();
    auto loaded = DebuggedModules::load(modules);
    if (!loaded)
        return refused(std::move(loaded).error());
    program->library.append_range(std::move(modules));

    auto output = ProgramOutput::create(events);
    if (!output)
        return refused(std::move(output).error());
    return std::make_unique<DebuggedProgram>(_surroundings,
                                             options,
                                             *std::move(program),
                                             *std::move(loaded),
                                             std::make_unique<ExpressionCompiler>(std::move(sources)),
                                             *std::move(output));
}

// ---- DebuggedProgram: called by the user's side

DebuggedProgram::DebuggedProgram(DebugSurroundings surroundings,
                                 LaunchOptions options,
                                 program::Program program,
                                 DebuggedModules modules,
                                 std::unique_ptr<ExpressionCompiler> expressions,
                                 std::unique_ptr<ProgramOutput> output):
    _surroundings { std::move(surroundings) },
    _options { std::move(options) },
    _program { std::move(program) },
    _modules { std::move(modules) },
    _expressions { std::move(expressions) },
    _output { std::move(output) },
    // Each call into the program from outside begins anew: the program of the next module, too.
    _debugger { *this, { .entry = debug::StopAtEntry::Yes } }
{
    if (_options.stopAtStart == StopAtStart::Yes)
        _goal = { .kind = ResumeKind::StepIn, .reason = StopReason::Start };
}

DebuggedProgram::~DebuggedProgram()
{
    _output->interrupt(ProgramOutput::Ending::AtOnce);
    {
        auto const lock = std::scoped_lock { _mutex };
        _isEndWanted = true;
        _changed.notify_all();
        if (_phase == Phase::Running)
            _debugger.requestPause();
    }
    if (_thread.joinable())
        _thread.join();
}

DebuggedProgram::Check DebuggedProgram::checkFor(uint32_t id,
                                                 WantedBreakpoint const& wanted,
                                                 SourceModule const& source,
                                                 SourceLines::Line const& line)
{
    auto check = Check { .id = id, .wanted = wanted, .conditions = {}, .messages = {} };
    auto const message = wanted.logMessage.empty() ? std::string {} : expressionOfMessage(wanted.logMessage);
    for (auto const& place: line.places)
    {
        auto const range = source.lines.rangeAt(place).value_or(typedtree::SourceRange {});
        auto const where = ExpressionPlace { .source = &source,
                                             .function = place.function,
                                             .place = { .line = range.line, .column = range.column } };
        if (!wanted.condition.empty())
            check.conditions.emplace(
                place.function,
                _expressions->compile(where, wanted.condition)
                    .and_then([](std::shared_ptr<Expression> found) -> ExpressionCompiler::Result {
                        if (!found->isCondition())
                            return std::unexpected { std::string { "it is no 'bool'" } };
                        return found;
                    }));
        if (!message.empty())
            check.messages.emplace(place.function, _expressions->compile(where, message));
    }
    return check;
}

std::vector<Breakpoint> DebuggedProgram::setBreakpoints(std::filesystem::path const& file,
                                                        std::span<WantedBreakpoint const> wanted)
{
    auto const identity = identityOf(file);
    auto const sources = _modules.sources();
    auto const source =
        std::ranges::find(sources, identity, [](SourceModule const& each) { return identityOf(each.file); });
    auto const module = static_cast<std::size_t>(source - sources.begin());

    auto result = std::vector<Breakpoint> {};
    auto places = std::map<std::pair<std::size_t, uint32_t>, std::vector<std::shared_ptr<Check const>>> {};
    for (auto const& each: wanted)
    {
        auto const id =
            _ids.try_emplace({ identity, each.line }, static_cast<uint32_t>(_ids.size()) + 1).first->second;
        if (source == sources.end())
        {
            result.push_back({ .id = id, .line = {}, .message = "the program does not use this file" });
            continue;
        }
        auto const found = source->lines.lineFrom(each.line);
        if (!found)
        {
            result.push_back({ .id = id, .line = {}, .message = "there is no code here or below" });
            continue;
        }
        auto check = std::make_shared<Check const>(checkFor(id, each, *source, *found));
        // A line can be in several functions, and not all have the same names.
        auto const problemIn = [](auto const& expressions, std::string_view what) {
            auto const isWrong = [](auto const& entry) {
                return !entry.second;
            };
            return expressions.empty() || !std::ranges::all_of(expressions, isWrong)
                       ? std::string {}
                       : std::format("{}: {}", what, expressions.begin()->second.error());
        };
        auto message = problemIn(check->conditions, "the condition is not used");
        if (message.empty())
            message = problemIn(check->messages, "the message cannot be made");
        result.push_back({ .id = id, .line = found->line, .message = std::move(message) });
        places[{ module, found->line }].push_back(std::move(check));
    }

    auto lock = std::unique_lock { _mutex };
    std::erase_if(_wanted, [&](auto const& entry) { return entry.first.first == module; });
    _wanted.insert(places.begin(), places.end());
    _isWantedNew = true;
    switch (_phase)
    {
        case Phase::Ready: applyBreakpoints(); break;
        // Its thread sees them when it goes on.
        case Phase::Stopped: break;
        case Phase::Running: _debugger.requestPause(); break;
        case Phase::Ended: break;
    }
    return result;
}

std::expected<void, Refusal> DebuggedProgram::start()
{
    auto const lock = std::scoped_lock { _mutex };
    if (_phase != Phase::Ready)
        return std::unexpected { Refusal::AlreadyStarted };
    _phase = Phase::Running;
    _thread = std::thread { [this] { run(); } };
    return {};
}

std::expected<void, Refusal> DebuggedProgram::resume(ResumeKind kind)
{
    auto const lock = std::scoped_lock { _mutex };
    if (_phase != Phase::Stopped)
        return std::unexpected { Refusal::NotStopped };
    _phase = Phase::Running;
    _answer = kind;
    _changed.notify_all();
    return {};
}

void DebuggedProgram::pause()
{
    auto const lock = std::scoped_lock { _mutex };
    if (_phase != Phase::Running)
        return;
    _isPauseWanted = true;
    _debugger.requestPause();
}

void DebuggedProgram::terminate()
{
    auto const lock = std::scoped_lock { _mutex };
    if (_phase == Phase::Ready || _phase == Phase::Ended)
        return;
    _output->interrupt(std::exchange(_isEndWanted, true) ? ProgramOutput::Ending::AtOnce
                                                         : ProgramOutput::Ending::WithCleanup);
    _changed.notify_all();
    if (_phase == Phase::Running)
        _debugger.requestPause();
}

std::expected<void, Refusal> DebuggedProgram::perform(Task const& task)
{
    auto lock = std::unique_lock { _mutex };
    if (_phase != Phase::Stopped)
        return std::unexpected { Refusal::NotStopped };
    _task = &task;
    _changed.notify_all();
    _changed.wait(lock, [&] { return _task == nullptr; });
    return {};
}

std::expected<StackPage, Refusal> DebuggedProgram::stack(uint32_t first, uint32_t count)
{
    auto page = StackPage {};
    return perform([&](debug::PausedGuest& guest) {
               auto const shown = shownFrames(guest);
               page.total = static_cast<uint32_t>(shown.size());
               for (auto const index: shown | std::views::drop(first) | std::views::take(count))
               {
                   auto const& frame = guest.frames()[index];
                   auto const& source = *_modules.sourceOf(guest, frame);
                   auto const name = source.functions.find(frame.location.function);
                   page.frames.push_back({
                       .function = name != source.functions.end() ? name->second : std::string {},
                       .place = source.lines.rangeAt(frame.location)
                                    .transform([&](typedtree::SourceRange const& range) {
                                        return SourcePlace { .file = source.file,
                                                             .line = range.line,
                                                             .column = range.column };
                                    }),
                   });
               }
           })
        .transform([&] { return std::move(page); });
}

std::expected<std::vector<Scope>, Refusal> DebuggedProgram::scopes(uint32_t frame)
{
    auto result = std::expected<std::vector<Scope>, Refusal> {};
    return perform([&](debug::PausedGuest& guest) {
               auto const shown = shownFrames(guest);
               if (frame >= shown.size())
               {
                   result = std::unexpected { Refusal::NoSuchFrame };
                   return;
               }
               for (auto const kind: { ScopeKind::Locals, ScopeKind::TopLevel })
               {
                   auto const group =
                       VariablesGroup { FrameVariables { .frame = shown[frame], .kind = kind } };
                   // Editors open the first scope, so an empty one would hide the other.
                   if (!read(guest, group, 0, 1).empty())
                       result->push_back({ .kind = kind, .variables = remember(group) });
               }
           })
        .and_then([&] { return std::move(result); });
}

std::expected<Variable, std::string> DebuggedProgram::evaluate(uint32_t frame, std::string_view expression)
{
    auto const refused = [](Refusal why) {
        return std::unexpected { std::string { describe(why) } };
    };
    auto where = std::optional<ExpressionPlace> {};
    auto index = uint32_t { 0 };
    auto known = std::optional<Variable> {};
    auto const found = perform([&](debug::PausedGuest& guest) {
        auto const shown = shownFrames(guest);
        if (frame >= shown.size())
            return;
        index = shown[frame];
        auto const& stands = guest.frames()[index];
        auto const& source = *_modules.sourceOf(guest, stands);
        where = ExpressionPlace { .source = &source,
                                  .function = stands.location.function,
                                  .place = placeOf(source, stands) };
        // Names and fields are there already, also those that no expression can use, such as a `ref`.
        if (auto value = followPath(guest, index, pathIn(expression)))
        {
            value->name = expression;
            known = asVariable(*std::move(value));
        }
    });
    if (!found)
        return refused(found.error());
    if (!where)
        return refused(Refusal::NoSuchFrame);
    if (known)
        return *std::move(known);

    auto const compiled = _expressions->compile(*where, expression);
    if (!compiled)
        return std::unexpected { compiled.error() };
    auto answer = std::expected<Variable, std::string> {};
    auto const done = perform([&](debug::PausedGuest& guest) {
        auto const scope = isoline::api::RootScope { guest.store() };
        auto& what = **compiled;
        answer = compute(guest, index, what).transform([&](Computed const& computed) {
            auto const& value = computed.value;
            // Its parts can be looked at until the program goes on.
            if (codegen::isCountedType(what.runtimeType))
                _results.push_back(value);
            return asVariable(Values { guest, *_access }.show(std::string { expression },
                                                              { .tables = &what.module->compiled().debug,
                                                                .id = what.type,
                                                                .descriptions = computed.descriptions },
                                                              value,
                                                              what.runtimeType));
        });
    });
    if (!done)
        return refused(done.error());
    return answer;
}

std::expected<std::vector<Variable>, Refusal> DebuggedProgram::variables(VariablesId group,
                                                                         uint32_t first,
                                                                         uint32_t count)
{
    auto result = std::expected<std::vector<Variable>, Refusal> {};
    return perform([&](debug::PausedGuest& guest) {
               auto const number = std::to_underlying(group);
               if (number < _firstGroup || number - _firstGroup >= _groups.size())
               {
                   result = std::unexpected { Refusal::NoSuchVariables };
                   return;
               }
               // A copy, since each part that has parts itself is remembered, too.
               auto const wanted = _groups[number - _firstGroup];
               for (auto& value: read(guest, wanted, first, count))
                   result->push_back(asVariable(std::move(value)));
           })
        .and_then([&] { return std::move(result); });
}

// ---- DebuggedProgram: on the program's thread

void DebuggedProgram::run() noexcept
{
    for (auto const& warning: _program.warnings)
        std::ignore = _output->write(runtime::Stream::Error, program::toLine(warning) + "\n");
    auto system = program::System { program::System::Surroundings {
        .variables = _surroundings.variables,
        .directory = _surroundings.directory,
        .terminal = {},
        .standard = _output->streams(),
        .endoProgram = _surroundings.endoProgram,
        .processes = _surroundings.processes,
        // No terminal sends Ctrl-C to them, and that of an editor is not for them.
        .programGroup = commands::ProgramGroup::Own,
        .arguments = _options.arguments,
    } };
    auto const file = frontend::pathForMessage(_modules.sources().back().file);
    auto const ending =
        system.createSession(*_output, nullptr, nullptr, &_debugger).and_then([&](runtime::Session session) {
            _access = session.debugAccess();
            _session = &session;
            return program::run(session, std::move(_program));
        });
    {
        auto const lock = std::scoped_lock { _mutex };
        _phase = Phase::Ended;
    }
    if (!ending)
    {
        _output->tell(ProgramEnd { .exitCode = EXIT_FAILURE, .message = ending.error() });
        return;
    }
    auto [code, message] = program::exitOf(*ending, file);
    _output->tell(ProgramEnd { .exitCode = code, .message = std::move(message) });
}

debug::Resume DebuggedProgram::onStop(debug::PausedGuest& guest)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        applyBreakpoints();
        // Its cleanup is not to stop again.
        if (_isEndWanted)
            return towardsEnd(guest);
        if (std::exchange(_isPauseWanted, false))
            _goal = { .kind = ResumeKind::StepIn, .reason = StopReason::Pause };
    }
    if (auto const hit = guest.breakpoint())
    {
        auto const found = std::ranges::find_if(
            _set, [&](auto const& entry) { return std::ranges::contains(entry.second.set, *hit); });
        if (found == _set.end())
            return { .kind = debug::ResumeKind::Proceed };
        // Each one counts, whether or not another one stops.
        auto stop = std::optional<Stop> {};
        for (auto& each: found->second.checks)
            if (auto wanted = reach(guest, each); wanted && !stop)
                stop = std::move(wanted);
        return stop ? show(guest, *stop) : debug::Resume { .kind = debug::ResumeKind::Proceed };
    }
    // Asked only to have the breakpoints set.
    if (_goal.kind == ResumeKind::Continue)
        return { .kind = debug::ResumeKind::Continue };
    if (guest.reason() == debug::StopReason::Pause && _goal.reason != StopReason::Pause)
        return { .kind = debug::ResumeKind::Proceed };
    if (auto onwards = towardsGoal(guest))
        return *std::move(onwards);
    return show(guest, { .reason = _goal.reason, .breakpoint = {} });
}

std::optional<Stop> DebuggedProgram::reach(debug::PausedGuest& guest, CountedCheck& counted)
{
    auto const& check = *counted.check;
    auto const scope = isoline::api::RootScope { guest.store() };
    auto const function = guest.frames().front().location.function;
    auto const stop = [&](std::string problem) {
        return Stop { .reason = StopReason::Breakpoint,
                      .breakpoint = check.id,
                      .problem = std::move(problem) };
    };
    auto const computeFor = [&](std::map<uint32_t, ExpressionCompiler::Result> const& expressions) {
        return expressions.at(function).and_then([&](std::shared_ptr<Expression> const& expression) {
            return compute(guest, 0, *expression).transform([](Computed const& computed) {
                return computed.value;
            });
        });
    };
    if (!check.conditions.empty())
    {
        auto const value = computeFor(check.conditions);
        if (!value)
            return stop(
                std::format("the condition '{}' is not used: {}", check.wanted.condition, value.error()));
        auto const* const truth = *value ? std::get_if<isoline::api::I32>(&**value) : nullptr;
        if (truth != nullptr && truth->bits == 0)
            return std::nullopt;
    }
    ++counted.hits;
    if (check.wanted.hits && !isMet(*check.wanted.hits, counted.hits))
        return std::nullopt;
    if (check.messages.empty())
        return stop({});
    auto const text = computeFor(check.messages).and_then([&](RawValue const& value) {
        auto written = Values { guest, *_access }.stringOf(value, MaxMessageLength);
        release(guest, value);
        return written ? std::expected<std::string, std::string> { *std::move(written) }
                       : std::unexpected { std::string { "it is no text" } };
    });
    if (text)
        _output->tell(std::string_view { TextDecoder {}.decode(text->substr(0, MaxMessageLength)) + "\n" });
    else
        _output->tell(std::string_view {
            std::format("the message '{}' cannot be made: {}\n", check.wanted.logMessage, text.error()) });
    return std::nullopt;
}

std::expected<DebuggedProgram::Computed, std::string> DebuggedProgram::compute(debug::PausedGuest& guest,
                                                                               uint32_t frame,
                                                                               Expression& expression)
{
    auto const& stands = guest.frames()[frame];
    auto const& source = *_modules.sourceOf(guest, stands);
    auto const& tables = source.shared->compiled().debug;
    auto const main = placeOfMain(guest, stands);
    auto values = Values { guest, *_access };
    auto const missing = [](std::string const& name) {
        return std::unexpected { std::format("'{}' has no value yet", name) };
    };

    auto arguments = std::vector<isoline::api::Value> {};
    auto shared = std::vector<isoline::api::Value> {}; // the function takes over counted ones
    auto known = std::vector<uint32_t> {};             // what the type variables of the frame stand for
    // Whether a slot has the address of a value, whose type is a variable.
    auto const isAddress = [&](codegen::DebugVariable const& variable, isoline::api::Value const& value) {
        auto const* const type = std::get_if<typedtree::TypeVariable>(&tables.types[variable.type]);
        auto const* const slot = std::get_if<isoline::api::I64>(&value);
        if (type == nullptr || slot == nullptr || type->index >= known.size())
            return false;
        auto kind = std::array<std::byte, sizeof(uint32_t)> {};
        return _access->readMemory(known[type->index], kind)
               && std::bit_cast<uint32_t>(kind) >= FirstKindWithUsers && slot->bits >= codegen::FirstAddress;
    };
    for (auto const& [variable, value]: expression.arguments)
    {
        auto const raw = variable != nullptr ? values.valueOf(frame, tables, *variable)
                                             : values.valueOf(stands.instance, tables, *value, main);
        if (!raw)
            return missing(variable != nullptr ? variable->name : value->name);
        if (!*raw)
            continue;
        arguments.push_back(**raw);
        if (codegen::isCountedType(variable != nullptr ? variable->runtimeType : value->runtimeType))
            shared.push_back(**raw);
        if (variable == nullptr)
            continue;
        if (known.empty())
            known = values.descriptionsOf(frame, *variable);
        if (isAddress(*variable, **raw))
            shared.emplace_back(
                isoline::api::I32 { static_cast<uint32_t>(std::get<isoline::api::I64>(**raw).bits) });
    }
    auto descriptions = std::vector<uint32_t> {};
    for (auto const index: expression.typeVariables)
    {
        if (index >= known.size() || known[index] == 0)
            return std::unexpected { std::string { "not all types in it are known" } };
        descriptions.push_back(known[index]);
        arguments.emplace_back(isoline::api::I32 { known[index] });
    }
    if (!expression.instance)
    {
        auto instance = _session->instantiateBeside(*expression.module);
        if (!instance)
            return std::unexpected { std::move(instance).error() };
        expression.instance = *std::move(instance);
    }
    // It has top-level values of its own, which get those of the program.
    for (auto const& [value, name]: expression.values)
    {
        auto const raw = values.valueOf(stands.instance, tables, *value, main);
        if (!raw)
            return missing(value->name);
        auto const global = *raw ? expression.instance->global(name) : std::nullopt;
        if (*raw && (!global || !guest.store().setGlobal(*global, **raw)))
            return std::unexpected { std::format("'{}' cannot be read", value->name) };
    }

    auto const function = expression.instance->function(codegen::QuestionName);
    if (!function)
        return std::unexpected { std::string { "it cannot be called" } };
    auto const heap = shared.empty() ? std::nullopt : _access->counted();
    for (auto const& argument: shared)
        if (!heap || !guest.call(heap->keep, std::span { &argument, 1 }, {}, BudgetAround))
            return std::unexpected { std::string { "it cannot be called" } };
    auto results = std::vector<isoline::api::Value>(expression.hasResult ? 1 : 0);
    auto problem = std::string {};
    _session->undisturbed(PatienceForExpressions, [&] {
        _output->answerTo(ProgramOutput::Asking::Debugger);
        std::ignore = guest.call(_access->beginLook, {}, {}, BudgetAround);
        auto const budget = debug::StepBudget { .steps = _surroundings.stepsOfExpressions };
        if (auto const called = guest.call(*function, arguments, results, budget); !called)
            problem = _session->reasonOf(called.error());
        std::ignore = guest.call(_access->endLook, {}, {}, BudgetAround);
        _output->answerTo(ProgramOutput::Asking::Program);
    });
    if (!problem.empty())
        return std::unexpected { std::move(problem) };
    return Computed { .value = results.empty() ? RawValue {} : RawValue { results.front() },
                      .descriptions = std::move(descriptions) };
}

std::optional<ShownValue> DebuggedProgram::followPath(debug::PausedGuest& guest,
                                                      uint32_t frame,
                                                      std::span<std::string_view const> path) const
{
    if (path.empty())
        return std::nullopt;
    auto const named = [](std::vector<ShownValue> values, std::string_view name) {
        auto const found = std::ranges::find(values, name, &ShownValue::name);
        return found != values.end() ? std::optional { std::move(*found) } : std::nullopt;
    };
    auto const inScope = [&](ScopeKind kind) {
        return named(read(guest, FrameVariables { .frame = frame, .kind = kind }, 0, MaxParts), path.front());
    };
    auto value = inScope(ScopeKind::Locals).or_else([&] { return inScope(ScopeKind::TopLevel); });
    for (auto const name: path | std::views::drop(1))
        value = value.and_then([&](ShownValue const& whole) {
            return whole.parts ? named(read(guest, *whole.parts, 0, MaxParts), name) : std::nullopt;
        });
    return value;
}

std::optional<debug::Resume> DebuggedProgram::towardsGoal(debug::PausedGuest& guest)
{
    auto const frames = guest.frames();
    if (frames.empty())
        return debug::Resume { .kind = debug::ResumeKind::Continue };
    auto const& frame = frames.front();
    auto const* const source = _modules.sourceOf(guest, frame);
    auto const isStep = guest.reason() == debug::StopReason::Step;
    if (_goal.kind == ResumeKind::StepOut)
    {
        // Back in a caller, which stands within its line. In one without source it goes on outwards.
        if (isStep && source != nullptr)
            return std::nullopt;
        return debug::Resume { .kind = isStep ? debug::ResumeKind::StepOut : debug::ResumeKind::Proceed };
    }
    // A step that ended a function without a line to go on with ends in the caller at its next line.
    if (source != nullptr && source->lines.isLineStart(frame.location))
        return std::nullopt;
    // Code without source calls the program's functions again, such as that of `map`, and those have lines.
    auto const isInto = _goal.kind == ResumeKind::StepIn || source == nullptr;
    return debug::Resume { .kind = isInto ? debug::ResumeKind::StepIn : debug::ResumeKind::StepOver,
                           .within = _modules.passedBy(guest, frame) };
}

debug::Resume DebuggedProgram::towardsEnd(debug::PausedGuest& guest) const
{
    // On its own the program asks for Ctrl-C only in loops, recursion and commands: other lines would still
    // run. There is no access while the session is being made, before anything of the program runs.
    if (_access)
        std::ignore = guest.store().setGlobal(_access->askEverywhere, isoline::api::I32 { 1 });
    return { .kind = debug::ResumeKind::Continue };
}

debug::Resume DebuggedProgram::show(debug::PausedGuest& guest, Stop const& stop)
{
    {
        auto const lock = std::scoped_lock { _mutex };
        _phase = Phase::Stopped;
        _answer.reset();
    }
    _output->tell(stop);

    auto lock = std::unique_lock { _mutex };
    while (true)
    {
        _changed.wait(lock, [&] { return _task != nullptr || _answer || _isEndWanted; });
        if (auto const* const task = _task)
        {
            // Whoever asked waits, so nothing else changes meanwhile.
            lock.unlock();
            (*task)(guest);
            lock.lock();
            _task = nullptr;
            _changed.notify_all();
            continue;
        }
        break;
    }
    forgetVariables();
    for (auto const& result: std::exchange(_results, {}))
        release(guest, result);
    _phase = Phase::Running;
    applyBreakpoints();
    if (_isEndWanted)
        return towardsEnd(guest);

    _goal = { .kind = *std::exchange(_answer, std::nullopt), .reason = StopReason::Step };
    if (_goal.kind == ResumeKind::Continue)
        return { .kind = debug::ResumeKind::Continue };
    if (_goal.kind == ResumeKind::StepOut)
        return { .kind = debug::ResumeKind::StepOut };
    return { .kind =
                 _goal.kind == ResumeKind::StepIn ? debug::ResumeKind::StepIn : debug::ResumeKind::StepOver,
             .within = _modules.passedBy(guest, guest.frames().front()) };
}

void DebuggedProgram::applyBreakpoints()
{
    if (!std::exchange(_isWantedNew, false))
        return;
    std::erase_if(_set, [&](auto const& entry) {
        if (_wanted.contains(entry.first))
            return false;
        for (auto const id: entry.second.set)
            std::ignore = _debugger.clearBreakpoint(id);
        return true;
    });
    for (auto const& [place, checks]: _wanted)
    {
        auto const [known, isNew] = _set.try_emplace(place);
        auto const before = std::exchange(known->second.checks, {});
        for (auto const& check: checks)
        {
            auto const same = std::ranges::find_if(before, [&](CountedCheck const& each) {
                return each.check->id == check->id && each.check->wanted == check->wanted;
            });
            known->second.checks.push_back({ .check = check, .hits = same != before.end() ? same->hits : 0 });
        }
        if (!isNew)
            continue;
        auto const& source = _modules.sources()[place.first];
        auto const line = source.lines.lineFrom(place.second);
        if (!line)
            continue;
        for (auto const& where: line->places)
            if (auto const set = _debugger.setBreakpoint(source.module, where))
                known->second.set.push_back(*set);
    }
}

std::vector<uint32_t> DebuggedProgram::shownFrames(debug::PausedGuest const& guest) const
{
    auto const frames = guest.frames();
    return std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(frames.size()))
           | std::views::filter(
               [&](uint32_t index) { return _modules.sourceOf(guest, frames[index]) != nullptr; })
           | std::ranges::to<std::vector>();
}

codegen::SourcePlace DebuggedProgram::placeOf(SourceModule const& source, debug::FrameInfo const& frame)
{
    auto const range = source.lines.rangeAt(frame.location).value_or(typedtree::SourceRange {});
    return { .line = range.line, .column = range.column };
}

std::optional<codegen::SourcePlace> DebuggedProgram::placeOfMain(debug::PausedGuest const& guest,
                                                                 debug::FrameInfo const& frame) const
{
    auto const& source = *_modules.sourceOf(guest, frame);
    // The top-level statements run as long as one of the callers is their function.
    auto const main = std::ranges::find_if(guest.frames(), [&](debug::FrameInfo const& each) {
        return each.instance == frame.instance
               && each.location.function == source.shared->compiled().debug.main;
    });
    return main != guest.frames().end() ? std::optional { placeOf(source, *main) } : std::nullopt;
}

Variable DebuggedProgram::asVariable(ShownValue value)
{
    return { .name = std::move(value.name),
             .type = std::move(value.type),
             .text = std::move(value.text),
             .parts = value.parts ? remember(*std::move(value.parts)) : NoVariables };
}

std::vector<ShownValue> DebuggedProgram::read(debug::PausedGuest& guest,
                                              VariablesGroup const& group,
                                              uint32_t first,
                                              uint32_t count) const
{
    auto values = Values { guest, *_access };
    if (auto const* const value = std::get_if<ValueWithParts>(&group))
        return values.parts(*value, first, count);

    auto const [index, kind] = std::get<FrameVariables>(group);
    auto const& frame = guest.frames()[index];
    auto const& source = *_modules.sourceOf(guest, frame);
    auto const& tables = source.shared->compiled().debug;
    auto const all = kind == ScopeKind::Locals
                         ? values.variables(index, tables, placeOf(source, frame))
                         : values.topLevelValues(frame.instance, tables, placeOfMain(guest, frame));
    return all | std::views::drop(first) | std::views::take(count) | std::views::as_rvalue
           | std::ranges::to<std::vector>();
}

VariablesId DebuggedProgram::remember(VariablesGroup group)
{
    _groups.push_back(std::move(group));
    return static_cast<VariablesId>(_firstGroup + static_cast<uint32_t>(_groups.size()) - 1);
}

void DebuggedProgram::release(debug::PausedGuest& guest, RawValue const& value) const
{
    if (!value || !std::holds_alternative<isoline::api::I32>(*value))
        return;
    if (auto const heap = _access->counted())
        std::ignore = guest.call(heap->release, std::span { &*value, 1 }, {}, BudgetAround);
}

void DebuggedProgram::forgetVariables()
{
    _firstGroup += static_cast<uint32_t>(_groups.size());
    _groups.clear();
}

} // namespace endo::debugger
