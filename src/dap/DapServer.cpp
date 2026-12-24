// SPDX-License-Identifier: Apache-2.0
#include <editor-protocol/JsonTransport.hpp>

#include <core/Utf8Path.hpp>

#include <algorithm>
#include <array>
#include <exception>
#include <filesystem>
#include <format>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>

#include <dap/DapServer.hpp>

namespace endo::dap
{

namespace
{
    using debugger::ResumeKind;
    using nlohmann::json;

    /// Endo's programs have one thread as far as a debugger can tell.
    constexpr auto OnlyThread = 1;

    constexpr auto All = std::numeric_limits<uint32_t>::max();

    /// The requests that let the program go on.
    struct ResumeCommand
    {
        std::string_view name; ///< The request.
        ResumeKind kind {};    ///< How.
    };

    constexpr auto ResumeCommands = std::array {
        ResumeCommand { .name = "continue", .kind = ResumeKind::Continue },
        ResumeCommand { .name = "next", .kind = ResumeKind::StepOver },
        ResumeCommand { .name = "stepIn", .kind = ResumeKind::StepIn },
        ResumeCommand { .name = "stepOut", .kind = ResumeKind::StepOut },
    };

    /// Which category of output the protocol calls what.
    struct Category
    {
        debugger::OutputKind kind {};
        std::string_view name;
    };

    constexpr auto Categories = std::array {
        Category { .kind = debugger::OutputKind::Output, .name = "stdout" },
        Category { .kind = debugger::OutputKind::Errors, .name = "stderr" },
        Category { .kind = debugger::OutputKind::Debugger, .name = "console" },
    };

    /// @return A path of the client. JSON has only UTF-8, so there is always one.
    [[nodiscard]] std::filesystem::path pathOf(std::string const& text)
    {
        return core::pathFromUtf8(text).value_or(std::filesystem::path {});
    }

    [[nodiscard]] std::string_view nameOf(debugger::StopReason reason) noexcept
    {
        switch (reason)
        {
            case debugger::StopReason::Start: return "entry";
            case debugger::StopReason::Breakpoint: return "breakpoint";
            case debugger::StopReason::Step: return "step";
            case debugger::StopReason::Pause: return "pause";
        }
        return "pause";
    }

    [[nodiscard]] Scope scopeOf(debugger::Scope const& scope)
    {
        auto const isLocal = scope.kind == debugger::ScopeKind::Locals;
        return { .name = isLocal ? "Locals" : "Top level",
                 .variablesReference = std::to_underlying(scope.variables),
                 .presentationHint = isLocal ? "locals" : "" };
    }

    /// @return A number of a request; @p fallback if it is missing, and also for 0, which stands for "all".
    [[nodiscard]] uint32_t countIn(json const& arguments, std::string_view name, uint32_t fallback)
    {
        auto const found = arguments.find(name);
        auto const count = found == arguments.end() || found->is_null() ? 0 : found->get<int64_t>();
        return count <= 0 || std::cmp_greater(count, All) ? fallback : static_cast<uint32_t>(count);
    }
} // namespace

DapServer::DapServer(std::istream& input,
                     std::ostream& output,
                     debugger::IDebugLauncher& launcher,
                     std::vector<std::filesystem::path> moduleFolders):
    _input { &input },
    _channel { output },
    _launcher { &launcher },
    _moduleFolders { std::move(moduleFolders) }
{
}

void DapServer::run()
{
    while (_conversation == Conversation::GoesOn)
    {
        auto const body = editor_protocol::readMessageBody(*_input);
        if (!body)
            break; // the client is gone
        // Nobody can answer a message without a number, so one that is no JSON is passed over.
        auto const message = json::parse(*body, nullptr, false);
        if (message.is_object() && message.value("type", json {}) == "request")
            answer(message);
    }
    _session.reset();
}

std::vector<DapServer::Command> const& DapServer::commands()
{
    static auto const all = [] {
        auto result = std::vector<Command> {
            { .name = "initialize", .needs = Needs::Nothing, .handler = &DapServer::initialize },
            { .name = "launch", .needs = Needs::Initialize, .handler = &DapServer::launch },
            { .name = "attach", .needs = Needs::Initialize, .handler = &DapServer::attach },
            { .name = "configurationDone",
              .needs = Needs::Program,
              .handler = &DapServer::configurationDone },
            { .name = "setBreakpoints", .needs = Needs::Program, .handler = &DapServer::setBreakpoints },
            // Some clients send these although nothing of the kind is offered.
            { .name = "setExceptionBreakpoints",
              .needs = Needs::Initialize,
              .handler = &DapServer::setNoBreakpoints },
            { .name = "setFunctionBreakpoints",
              .needs = Needs::Initialize,
              .handler = &DapServer::setNoBreakpoints },
            { .name = "threads", .needs = Needs::Initialize, .handler = &DapServer::threads },
            { .name = "pause", .needs = Needs::Program, .handler = &DapServer::pause },
            { .name = "stackTrace", .needs = Needs::Program, .handler = &DapServer::stackTrace },
            { .name = "scopes", .needs = Needs::Program, .handler = &DapServer::scopes },
            { .name = "variables", .needs = Needs::Program, .handler = &DapServer::variables },
            { .name = "evaluate", .needs = Needs::Program, .handler = &DapServer::evaluate },
            { .name = "terminate", .needs = Needs::Program, .handler = &DapServer::terminate },
            { .name = "disconnect", .needs = Needs::Nothing, .handler = &DapServer::disconnect },
        };
        for (auto const& command: ResumeCommands)
            result.push_back(
                { .name = command.name, .needs = Needs::Program, .handler = &DapServer::resume });
        return result;
    }();
    return all;
}

void DapServer::answer(json const& message)
{
    auto request = Request {};
    try
    {
        message.at("seq").get_to(request.seq);
        message.at("command").get_to(request.command);
        auto const command = std::ranges::find(commands(), request.command, &Command::name);
        if (command == commands().end())
        {
            _channel.refuse(request, std::format("Endo's debugger does not support '{}'", request.command));
            return;
        }
        if (command->needs != Needs::Nothing && !_isInitialized)
        {
            _channel.refuse(request, "'initialize' has to come first");
            return;
        }
        if (command->needs == Needs::Program && !_session)
        {
            _channel.refuse(request, "no program was launched");
            return;
        }
        auto const found = message.find("arguments");
        (this->*command->handler)(request,
                                  found != message.end() && found->is_object() ? *found : json::object());
    }
    catch (json::exception const& error)
    {
        _channel.refuse(request, std::format("the request is malformed: {}", error.what()));
    }
    catch (std::exception const& error)
    {
        _channel.refuse(request, error.what());
    }
}

void DapServer::initialize(Request const& request, json const& arguments)
{
    _client = arguments.get<InitializeArguments>();
    if (_client.pathFormat != "path")
    {
        _channel.refuse(request, "Endo's debugger knows files only by their paths");
        return;
    }
    _isInitialized = true;
    // What is not named here is not supported.
    _channel.respond(request,
                     { { "supportsConfigurationDoneRequest", true },
                       { "supportsTerminateRequest", true },
                       { "supportsEvaluateForHovers", true },
                       { "supportsConditionalBreakpoints", true },
                       { "supportsHitConditionalBreakpoints", true },
                       { "supportsLogPoints", true } });
}

void DapServer::launch(Request const& request, json const& arguments)
{
    if (_session)
    {
        _channel.refuse(request, "the program was launched already");
        return;
    }
    auto const wanted = arguments.get<LaunchArguments>();
    _isDebugging = !wanted.noDebug;
    auto session =
        _launcher->launch({ .program = pathOf(wanted.program),
                            .arguments = wanted.args,
                            .moduleFolders = _moduleFolders,
                            .stopAtStart = wanted.stopOnEntry && _isDebugging ? debugger::StopAtStart::Yes
                                                                              : debugger::StopAtStart::No },
                          *this);
    if (!session)
    {
        _channel.refuse(request,
                        session.error() | std::views::join_with('\n') | std::ranges::to<std::string>());
        return;
    }
    _session = *std::move(session);
    _channel.respond(request);
    // Only now the lines are known that a breakpoint can be at.
    _channel.announce("initialized");
}

void DapServer::attach(Request const& request, json const& /*arguments*/)
{
    _channel.refuse(request, "Endo's debugger cannot join a running program; use 'launch'");
}

void DapServer::configurationDone(Request const& request, json const& /*arguments*/)
{
    _channel.answerFirst([&] {
        if (auto const started = _session->start(); !started)
        {
            _channel.refuse(request, describe(started.error()));
            return;
        }
        _channel.respond(request);
    });
}

void DapServer::setBreakpoints(Request const& request, json const& arguments)
{
    _channel.respond(request,
                     { { "breakpoints", breakpointsFor(arguments.get<SetBreakpointsArguments>()) } });
}

std::vector<Breakpoint> DapServer::breakpointsFor(SetBreakpointsArguments const& wanted)
{
    auto const firstLine = _client.linesStartAt1 ? 1 : 0;
    auto answers = std::vector<Breakpoint> {};
    auto requests = std::vector<debugger::WantedBreakpoint> {};
    auto positions = std::vector<std::size_t> {}; // of the answers for them
    for (auto const& [position, breakpoint]: std::views::enumerate(wanted.breakpoints))
    {
        answers.push_back({ .id = 0, .verified = false, .line = breakpoint.line, .message = {} });
        auto const hitCondition = breakpoint.hitCondition.value_or("");
        auto const hits = hitRuleOf(hitCondition);
        if (!_isDebugging)
        {
            answers.back().message = "the program runs without the debugger";
        }
        else if (!hitCondition.empty() && !hits)
        {
            answers.back().message = "the hit count has to be a number, or one behind '==', '<', '<=', '>', "
                                     "'>=' or '%'";
        }
        else if (breakpoint.line < firstLine)
        {
            answers.back().message = "there is no such line";
        }
        else
        {
            requests.push_back({ .line = static_cast<uint32_t>(breakpoint.line - firstLine + 1),
                                 .condition = breakpoint.condition.value_or(""),
                                 .hits = hits,
                                 .logMessage = breakpoint.logMessage.value_or("") });
            positions.push_back(static_cast<std::size_t>(position));
        }
    }
    if (!_isDebugging)
        return answers;
    // Also without lines, since the breakpoints that the file had are gone then.
    auto const set = _session->setBreakpoints(pathOf(wanted.path), requests);
    for (auto const& [position, breakpoint]: std::views::zip(positions, set))
    {
        auto& answer = answers[position];
        answer.id = breakpoint.id;
        answer.verified = breakpoint.line.has_value();
        if (breakpoint.line)
            answer.line = static_cast<int>(*breakpoint.line) - 1 + firstLine;
        if (!breakpoint.message.empty())
            answer.message = breakpoint.message;
    }
    return answers;
}

void DapServer::setNoBreakpoints(Request const& request, json const& arguments)
{
    auto answers = json::array();
    if (auto const wanted = arguments.find("breakpoints"); wanted != arguments.end())
        for ([[maybe_unused]] auto const& each: *wanted)
            answers.push_back(
                { { "verified", false },
                  { "message", "Endo's debugger does not support breakpoints on functions yet" } });
    _channel.respond(request, { { "breakpoints", std::move(answers) } });
}

void DapServer::resume(Request const& request, json const& /*arguments*/)
{
    auto const known = std::span { ResumeCommands };
    auto const command = std::ranges::find(known, request.command, &ResumeCommand::name);
    _channel.answerFirst([&] {
        if (auto const resumed = _session->resume(command->kind); !resumed)
        {
            _channel.refuse(request, describe(resumed.error()));
            return;
        }
        _channel.respond(request,
                         command->kind == ResumeKind::Continue ? json { { "allThreadsContinued", true } }
                                                               : json {});
    });
}

void DapServer::pause(Request const& request, json const& /*arguments*/)
{
    if (!_isDebugging)
    {
        _channel.refuse(request, "the program runs without the debugger");
        return;
    }
    _channel.answerFirst([&] {
        _session->pause();
        _channel.respond(request);
    });
}

void DapServer::threads(Request const& request, json const& /*arguments*/)
{
    _channel.respond(request,
                     { { "threads", json::array({ { { "id", OnlyThread }, { "name", "main" } } }) } });
}

void DapServer::stackTrace(Request const& request, json const& arguments)
{
    auto const first = countIn(arguments, "startFrame", 0);
    auto const stack = _session->stack(first, countIn(arguments, "levels", All));
    if (!stack)
    {
        _channel.refuse(request, describe(stack.error()));
        return;
    }
    auto frames = std::vector<StackFrame> {};
    for (auto const& [index, frame]: std::views::enumerate(stack->frames))
    {
        // The place in the stack names it, as long as the program is stopped.
        auto shown = StackFrame { .id = static_cast<int>(first) + static_cast<int>(index) + 1,
                                  .name = frame.function,
                                  .path = {},
                                  .line = 0,
                                  .column = 0 };
        if (frame.place)
        {
            shown.path = core::pathToUtf8(frame.place->file);
            shown.line = static_cast<int>(frame.place->line) - (_client.linesStartAt1 ? 0 : 1);
            shown.column = static_cast<int>(frame.place->column) - (_client.columnsStartAt1 ? 0 : 1);
        }
        frames.push_back(std::move(shown));
    }
    _channel.respond(request, { { "stackFrames", frames }, { "totalFrames", stack->total } });
}

void DapServer::scopes(Request const& request, json const& arguments)
{
    auto const id = arguments.at("frameId").get<int64_t>();
    auto const found = id < 1 || std::cmp_greater(id, All)
                           ? std::unexpected { debugger::Refusal::NoSuchFrame }
                           : _session->scopes(static_cast<uint32_t>(id - 1));
    if (!found)
    {
        _channel.refuse(request, describe(found.error()));
        return;
    }
    _channel.respond(
        request, { { "scopes", *found | std::views::transform(scopeOf) | std::ranges::to<std::vector>() } });
}

void DapServer::variables(Request const& request, json const& arguments)
{
    auto const group = debugger::VariablesId { arguments.at("variablesReference").get<uint32_t>() };
    auto const found =
        _session->variables(group, countIn(arguments, "start", 0), countIn(arguments, "count", All));
    if (!found)
    {
        _channel.refuse(request, describe(found.error()));
        return;
    }
    auto shown = std::vector<Variable> {};
    for (auto const& variable: *found)
        shown.push_back({ .name = variable.name,
                          .value = variable.text,
                          .type = variable.type,
                          .variablesReference = std::to_underlying(variable.parts) });
    _channel.respond(request, { { "variables", shown } });
}

void DapServer::evaluate(Request const& request, json const& arguments)
{
    // Without a frame, the innermost one is meant.
    auto const frame = countIn(arguments, "frameId", 1) - 1;
    auto const value = _session->evaluate(frame, arguments.at("expression").get<std::string>());
    if (!value)
    {
        _channel.refuse(request, value.error());
        return;
    }
    _channel.respond(request,
                     { { "result", value->text },
                       { "type", value->type },
                       { "variablesReference", std::to_underlying(value->parts) } });
}

void DapServer::terminate(Request const& request, json const& /*arguments*/)
{
    _channel.answerFirst([&] {
        _session->terminate();
        _channel.respond(request);
    });
}

void DapServer::disconnect(Request const& request, json const& /*arguments*/)
{
    // Ends the program, which can still tell something.
    _session.reset();
    _channel.respond(request);
    _conversation = Conversation::IsOver;
}

void DapServer::onStopped(debugger::Stop const& stop) noexcept
{
    auto body =
        json { { "reason", nameOf(stop.reason) }, { "threadId", OnlyThread }, { "allThreadsStopped", true } };
    if (stop.breakpoint)
        body["hitBreakpointIds"] = { *stop.breakpoint };
    if (!stop.problem.empty())
    {
        body["text"] = stop.problem;
        // Not every editor shows the text.
        onOutput(debugger::OutputKind::Debugger, stop.problem + '\n');
    }
    _channel.announce("stopped", std::move(body));
}

void DapServer::onOutput(debugger::OutputKind kind, std::string_view text) noexcept
{
    auto const rows = std::span { Categories };
    auto const row = std::ranges::find(rows, kind, &Category::kind);
    _channel.announce("output", { { "category", row->name }, { "output", text } });
}

void DapServer::onEnded(debugger::ProgramEnd const& end) noexcept
{
    if (!end.message.empty())
        onOutput(debugger::OutputKind::Errors, end.message + '\n');
    _channel.announce("exited", { { "exitCode", end.exitCode } });
    _channel.announce("terminated");
}

} // namespace endo::dap
