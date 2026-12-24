// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstdlib>
#include <format>
#include <ranges>
#include <utility>

#include <debugger/DebuggedProgram.hpp>
#include <frontend/check/Modules.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <program/EmbeddedLibrary.hpp>
#include <runtime/Session.hpp>

namespace endo::debugger
{

namespace debug = isoline::debug;

namespace
{
    /// The path by which a file is told apart from others, however it is written.
    std::filesystem::path identityOf(std::filesystem::path const& file)
    {
        auto failure = std::error_code {};
        auto known = std::filesystem::weakly_canonical(file, failure);
        return failure ? file.lexically_normal() : known;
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
    auto finder = frontend::FileModuleSource { _surroundings.files, options.moduleFolders };
    // Who ends a stopped program does not want the next line to run.
    auto program = program::compile(path,
                                    *std::move(source),
                                    finder,
                                    program::EmbeddedLibrary::instance(),
                                    frontend::DefaultEffectChecks,
                                    codegen::InterruptChecks::Everywhere);
    if (!program)
        return std::unexpected { program.error().diagnostics | std::views::transform(program::toLine)
                                 | std::ranges::to<std::vector>() };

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
    return std::make_unique<DebuggedProgram>(
        _surroundings, options, *std::move(program), *std::move(loaded), *std::move(output));
}

// ---- DebuggedProgram: called by the user's side

DebuggedProgram::DebuggedProgram(DebugSurroundings surroundings,
                                 LaunchOptions options,
                                 program::Program program,
                                 DebuggedModules modules,
                                 std::unique_ptr<ProgramOutput> output):
    _surroundings { std::move(surroundings) },
    _options { std::move(options) },
    _program { std::move(program) },
    _modules { std::move(modules) },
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

std::vector<Breakpoint> DebuggedProgram::setBreakpoints(std::filesystem::path const& file,
                                                        std::span<uint32_t const> lines)
{
    auto const wanted = identityOf(file);
    auto const sources = _modules.sources();
    auto const source =
        std::ranges::find(sources, wanted, [](SourceModule const& each) { return identityOf(each.file); });
    auto const module = static_cast<std::size_t>(source - sources.begin());

    auto result = std::vector<Breakpoint> {};
    auto places = std::map<std::pair<std::size_t, uint32_t>, uint32_t> {};
    for (auto const line: lines)
    {
        auto const id =
            _ids.try_emplace({ wanted, line }, static_cast<uint32_t>(_ids.size()) + 1).first->second;
        if (source == sources.end())
        {
            result.push_back({ .id = id, .line = {}, .message = "the program does not use this file" });
            continue;
        }
        auto const found = source->lines.lineFrom(line);
        if (!found)
        {
            result.push_back({ .id = id, .line = {}, .message = "there is no code here or below" });
            continue;
        }
        result.push_back({ .id = id, .line = found->line, .message = {} });
        places.try_emplace({ module, found->line }, id);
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
                   result->push_back(
                       { .name = std::move(value.name),
                         .type = std::move(value.type),
                         .text = std::move(value.text),
                         .parts = value.parts ? remember(*std::move(value.parts)) : NoVariables });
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
    auto breakpoint = std::optional<uint32_t> {};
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
        breakpoint = found->second.id;
        return show(guest, { .reason = StopReason::Breakpoint, .breakpoint = breakpoint });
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
    for (auto const& [place, id]: _wanted)
    {
        auto const [known, isNew] = _set.try_emplace(place);
        known->second.id = id;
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
    auto const placeOf = [&](debug::FrameInfo const& which) {
        auto const range = source.lines.rangeAt(which.location).value_or(typedtree::SourceRange {});
        return codegen::SourcePlace { .line = range.line, .column = range.column };
    };
    auto const all = [&] {
        if (kind == ScopeKind::Locals)
            return values.variables(index, tables, placeOf(frame));
        // The top-level statements run as long as one of the callers is their function.
        auto const main = std::ranges::find_if(guest.frames(), [&](debug::FrameInfo const& each) {
            return each.instance == frame.instance && each.location.function == tables.main;
        });
        return values.topLevelValues(frame.instance,
                                     tables,
                                     main != guest.frames().end() ? std::optional { placeOf(*main) }
                                                                  : std::nullopt);
    }();
    return all | std::views::drop(first) | std::views::take(count) | std::views::as_rvalue
           | std::ranges::to<std::vector>();
}

VariablesId DebuggedProgram::remember(VariablesGroup group)
{
    _groups.push_back(std::move(group));
    return static_cast<VariablesId>(_firstGroup + static_cast<uint32_t>(_groups.size()) - 1);
}

void DebuggedProgram::forgetVariables()
{
    _firstGroup += static_cast<uint32_t>(_groups.size());
    _groups.clear();
}

} // namespace endo::debugger
