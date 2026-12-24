// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/AgentTools.hpp>
#include <shell/agent/AgentView.hpp>
#include <shell/agent/CommandNames.hpp>
#include <shell/agent/LineRunner.hpp>
#include <shell/agent/PromptAgent.hpp>

#include <core/Clock.hpp>
#include <core/Environment.hpp>
#include <core/platform/MessageQueue.hpp>
#include <core/platform/PathUtils.hpp>
#include <core/platform/UserPaths.hpp>

#include <chrono>
#include <exception>
#include <format>
#include <functional>
#include <string_view>
#include <utility>

#include <agent/PermissionManager.hpp>
#include <agent/session/AgentWorker.hpp>
#include <commands/SystemText.hpp>
#include <frontend/Diagnostic.hpp>

namespace endo::agentmode
{

namespace
{
    /// At the end, ends the work of the agent and takes away from the session what was only made for one stay
    /// of the user. Has to be the last that is made of all that the agent works with.
    class Stay
    {
      public:
        Stay(agent::AgentSession& session, agent::AgentWorker& worker) noexcept:
            _session { &session }, _worker { &worker }
        {
        }

        Stay(Stay const&) = delete;
        Stay(Stay&&) = delete;
        Stay& operator=(Stay const&) = delete;
        Stay& operator=(Stay&&) = delete;

        ~Stay()
        {
            _worker->stop();
            _session->setToolRegistry(nullptr);
            _session->setPermissionManager(nullptr);
            _session->setTracer(nullptr);
            _session->setToolStatusCallback({});
            _session->setToolResultCallback({});
            _session->setTraceEventCallback({});
        }

      private:
        agent::AgentSession* _session; ///< Never null.
        agent::AgentWorker* _worker;   ///< Never null.
    };
} // namespace

void PromptAgent::run()
{
    auto const folder = commands::currentDirectory(_parts.workingDirectory);
    auto const ready = folder ? prepare(*folder) : std::unexpected(folder.error());
    if (!ready)
    {
        tell("the agent is not available: " + ready.error());
        return;
    }
    try
    {
        talk(*folder, openTrace());
    }
    catch (std::exception const& error)
    {
        // It must not take the shell with it.
        tell(std::format("the agent has to end: {}", error.what()));
    }
}

void PromptAgent::tell(std::string_view text) const
{
    auto& output = _parts.terminal.output();
    output.writeText("endo: " + frontend::printable(text), {});
    output.carriageReturn();
    output.linefeed();
    output.flush();
}

std::expected<void, std::string> PromptAgent::prepare(std::filesystem::path const& folder)
{
    if (!_parts.endo)
        return std::unexpected("the program of endo itself was not found, so no command could run");
    if (_state)
    {
        _state->conversations.moveTo(folder);
        return {};
    }
    // After a failure the user can log in and try again.
    auto config = _parts.loadConfig();
    auto models = _parts.openModels(config);
    if (!models)
        return std::unexpected(models.error());
    _state = std::make_unique<State>(std::move(config), *std::move(models));
    _state->conversations.moveTo(folder);
    return {};
}

std::string PromptAgent::openTrace()
{
    auto const& settings = _state->config.trace;
    if (_state->tracer || (!_parts.trace && !settings.enabled))
        return {};
    auto path = std::filesystem::path { _parts.trace.value_or("") };
    if (path.empty())
        path = settings.defaultPath;
    if (path.empty())
    {
        auto const directory = agent::resolveTraceLogDirectory();
        agent::pruneOldTraceFiles(directory, settings.maxFiles);
        path = directory
               / std::format("agent-trace-{:%Y%m%d-%H%M%S}.jsonl",
                             std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now()));
    }
    auto tracer = agent::AgentTracer::create(path);
    if (!tracer)
        return std::format("Nothing is traced: {}", tracer.error());
    auto const info = _state->models->info();
    _state->tracer.emplace(*std::move(tracer));
    _state->tracer->writeSessionHeader(info.providerName, info.modelName);
    return {};
}

void PromptAgent::talk(std::filesystem::path const& folder, std::string const& news)
{
    auto& [config, models, session, conversations, tracer] = *_state;
    auto const isNew = session.history().messages().empty();
    auto const resumed = isNew ? conversations.resume(config.session) : std::string {};

    auto answers = core::platform::MessageQueue<agent::FromAgentMessage> {};
    auto permissions = agent::PermissionManager { config.permissions };
    auto worker = agent::AgentWorker { session, answers };
    auto const runner = LineRunner { _parts.processes, *_parts.endo, worker.makeCancelCheck() };
    // The lines do not run in the session of the user, so its definitions do not count. Its environment does.
    auto const lineSession = newSession();
    auto const names = CommandNames { { .session = lineSession,
                                        .environment = _parts.environment,
                                        .files = _parts.files,
                                        .folder = folder,
                                        .startPath = _parts.startPath } };
    auto tools = AgentTools {
        { .provider = models->model(),
          .httpClient = models->httpClient(),
          .config = config,
          .runLine = std::bind_front(&LineRunner::run, &runner),
          .place = { .meaningOf = std::bind_front(&CommandNames::meaningOf, &names),
                     .project =
                         agent::ProjectFolder { folder, core::platform::homeDirectory(_parts.environment) } },
          .askUser = worker.makeAskUserCallback(),
          .isCancelled = worker.makeCancelCheck() }
    };
    auto const stay = Stay { session, worker };

    permissions.setPromptCallback(worker.makePermissionCallback());
    session.setToolRegistry(&tools.registry());
    session.setPermissionManager(&permissions);
    session.setMaxToolResultSize(config.maxToolResultSize);
    session.setMaxExplorationIterations(config.planMode.maxExplorationTurns);
    session.setTracer(tracer ? &*tracer : nullptr);
    worker.start();

    _context = std::async(std::launch::async,
                          [folder] { return buildAgentContext(folder, core::LiveEnvironment {}); });
    AgentView* shown = nullptr;
    auto const useContext = [&] {
        if (!_context.valid())
            return;
        auto const context = _context.get();
        session.setSystemPrompt(context.systemPrompt);
        tools.setExplorePrompt(context.exploreSystemPrompt);
        shown->setContext(context);
    };
    auto view = AgentView { { .surface = _parts.terminal,
                              .session = session,
                              .worker = worker,
                              .answers = answers,
                              .permissions = permissions,
                              .tools = tools.registry(),
                              .models = *models,
                              .conversations = conversations,
                              .config = config,
                              .folder = folder,
                              .prepare = useContext,
                              .clock = core::defaultSteadyClock() } };
    shown = &view;
    view.tell(news);
    view.tell(resumed);
    auto const lookForContext = std::function<void()> { [&] {
        if (_context.valid() && _context.wait_for(std::chrono::seconds { 0 }) == std::future_status::ready)
            useContext();
    } };
    _parts.runtime.blockOn(converse(&view, &lookForContext));
}

core::async::Task<void> PromptAgent::converse(AgentView* view, std::function<void()> const* lookForContext)
{
    while (!_parts.isTerminalGone())
    {
        view->update();
        auto activity = core::tui::runtime::Activity {};
        try
        {
            activity = co_await _parts.runtime.nextActivity(view->patience());
        }
        catch (core::async::OperationCancelled const&)
        {
            // The input of the terminal has ended. The prompt finds that out, too.
            co_return;
        }
        if (activity.event)
        {
            if (view->handle(*activity.event) == AgentView::Stay::No)
                co_return;
        }
        else
        {
            (*lookForContext)();
        }
    }
}

} // namespace endo::agentmode
