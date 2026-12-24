// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/AgentView.hpp>
#include <shell/agent/PlainText.hpp>

#include <core/tui/MarkdownRenderer.hpp>
#include <core/tui/Theme.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <variant>

#include <agent/commands/SlashCommandCompleter.hpp>
#include <agent/commands/SlashCommands.hpp>
#include <agent/context/FileReferenceExpander.hpp>
#include <agent/providers/ProviderModels.hpp>
#include <agent/tools/DiffRenderer.hpp>
#include <agent/tracing/TraceTerminalRenderer.hpp>
#include <agent/ui/ToolStatusComponent.hpp>
#include <frontend/Diagnostic.hpp>

namespace endo::agentmode
{

namespace
{
    using namespace std::chrono_literals;

    /// How often the screen is looked after while the agent works: it cannot wake the thread of the terminal.
    constexpr auto WorkInterval = 30ms;

    /// The same while nothing is expected but the user.
    constexpr auto IdleInterval = 250ms;

    core::tui::Style quiet()
    {
        return { .fg = core::tui::currentTheme().agentColors.statusText };
    }

    core::tui::Style bad()
    {
        return { .fg = core::tui::currentTheme().agentColors.errorText };
    }

    core::tui::Style marked()
    {
        return { .fg = core::tui::currentTheme().agentColors.leftBar };
    }

    /// @return Whether an event is a key that ends the work of the agent.
    bool isCancelKey(core::tui::InputEvent const& event)
    {
        auto const* const key = std::get_if<core::tui::KeyEvent>(&event);
        if (key == nullptr)
            return false;
        auto const modifiers = core::tui::withoutLockKeys(key->modifiers);
        return key->key == core::tui::KeyCode::Escape
               || (modifiers == core::tui::Modifier::Ctrl && (key->codepoint == 'c' || key->codepoint == 3));
    }

    /// @return Whether an event is Ctrl-C.
    bool isControlC(core::tui::InputEvent const& event)
    {
        return isCancelKey(event) && std::get<core::tui::KeyEvent>(event).key != core::tui::KeyCode::Escape;
    }

    /// @return An option or a question of the agent as one can show it.
    std::vector<std::string> printableAll(std::vector<std::string> const& texts)
    {
        auto result = std::vector<std::string> {};
        for (auto const& text: texts)
            result.push_back(frontend::printable(text));
        return result;
    }

    /// @return A plan whose texts one can show.
    agent::Plan printablePlan(agent::Plan plan)
    {
        plan.summary = frontend::printableLines(plan.summary);
        plan.riskAssessment = frontend::printableLines(plan.riskAssessment);
        plan.alternatives = printableAll(plan.alternatives);
        for (auto& step: plan.steps)
        {
            step.description = frontend::printable(step.description);
            step.filesTouched = printableAll(step.filesTouched);
        }
        return plan;
    }

    std::string_view withoutSpaces(std::string_view text)
    {
        auto const start = text.find_first_not_of(" \t");
        return start == std::string_view::npos ? std::string_view {}
                                               : text.substr(start, text.find_last_not_of(" \t") + 1 - start);
    }

    /// The answers to a question about a permission.
    struct PermissionAnswer
    {
        std::string_view option;
        agent::PermissionDecision decision;
        std::string_view echo;
    };

    constexpr auto PermissionAnswers = std::to_array<PermissionAnswer>({
        { .option = "Yes", .decision = agent::PermissionDecision::Approved, .echo = "Allowed" },
        { .option = "No", .decision = agent::PermissionDecision::Denied, .echo = "Refused" },
        // Only where the user can allow it, so it is the last one.
        { .option = "Yes, always for this tool",
          .decision = agent::PermissionDecision::ApprovedForSession,
          .echo = "Allowed from now on" },
    });

    /// The answers to a question about a plan.
    enum class PlanAnswer : std::uint8_t
    {
        Execute,
        CompactFirst,
        Discard,
        Revise,
    };

    constexpr auto PlanOptions = std::to_array<std::pair<PlanAnswer, std::string_view>>({
        { PlanAnswer::Execute, "Yes, execute" },
        { PlanAnswer::CompactFirst, "Yes, but shorten the conversation first" },
        { PlanAnswer::Discard, "No, discard it" },
        { PlanAnswer::Revise, "Revise it" },
    });
} // namespace

AgentView::Question::Question(core::tui::ScreenSurface& surface,
                              Topic about,
                              std::uint64_t id,
                              core::tui::QuestionConfig config):
    topic { about },
    request { id },
    component { std::move(config) },
    screen { surface, core::tui::ScreenConfig { .viewport = core::tui::Viewport::Inline } }
{
    screen.root().addChild(component);
    screen.setFocus(&component);
}

AgentView::AgentView(Parts parts):
    _parts { std::move(parts) },
    _screen { _parts.surface,
              core::tui::ScreenConfig { .viewport = core::tui::Viewport::Inline,
                                        .reflow = core::tui::DiffReflow::Inhibit } }
{
    registerCommands();

    auto commands = std::make_unique<agent::SlashCommandCompleter>(_commands);
    commands->setSessionNameProvider([this] {
        auto names = std::vector<std::string> {};
        for (auto const& each: _parts.conversations.all())
            names.push_back(each.name);
        return names;
    });
    auto files = std::make_unique<agent::FilePathCompleter>();
    _files = files.get();
    auto history = std::make_unique<agent::AgentHistoryProvider>();
    _history = history.get();
    _history->setEntries(_parts.conversations.questions());
    for (auto const& each: _history->entries())
        _field.inputField().addHistory(each);
    _field.addCompletionProvider(std::move(commands));
    _field.addCompletionProvider(std::move(files));
    _field.addCompletionProvider(std::move(history));
    _field.setPromptIndicator(_parts.config.promptIndicator);
    showModel();

    _screen.root().addChild(_field);
    _screen.setFocus(&_field);
    drawField();
}

AgentView::~AgentView()
{
    closeQuestion();
    if (_phase == Phase::Waiting)
        _screen.clearAndRelease();
    else
        endThinking();
    _parts.surface.output().flush();
}

AgentView::Stay AgentView::handle(core::tui::InputEvent const& event)
{
    if (auto const* const key = std::get_if<core::tui::KeyEvent>(&event);
        key != nullptr && core::tui::isModifierOnlyKey(key->key))
        return Stay::Yes;
    if (_question)
    {
        handleQuestion(event);
        return Stay::Yes;
    }
    if (_phase == Phase::Waiting)
        return handleField(event);
    handleWhileWorking(event);
    return Stay::Yes;
}

AgentView::Stay AgentView::handleField(core::tui::InputEvent const& event)
{
    using enum agent::AgentInputComponent::Action;
    switch (std::holds_alternative<core::tui::ResizeEvent>(event) ? Changed : _field.processInput(event))
    {
        case None: return Stay::Yes;
        case Submit: submit(); return Stay::Yes;
        case Abort: return Stay::No;
        case ClearScreen:
            _parts.surface.output().clearScreen();
            _screen.releaseCursor();
            break;
        case NewPrompt: _field.clear(); break;
        case CycleMode: _field.setPlanMode(!_field.planMode() && _parts.config.planMode.enabled); break;
        case CycleThinkingMode:
            withoutWorker([this] { _parts.models.changeThinking(); });
            showModel();
            break;
        case CycleModel: {
            auto const provider = _parts.models.provider();
            if (auto const models = agent::modelsForProvider(provider); !models.empty())
            {
                auto const next = agent::nextModel(models, _parts.models.info().modelName);
                std::ignore = chooseModel(next);
            }
            break;
        }
        case CommandPalette:
        case Changed: break;
    }
    _field.flushDeferredUpdates();
    drawField();
    return Stay::Yes;
}

void AgentView::handleWhileWorking(core::tui::InputEvent const& event)
{
    if (isCancelKey(event))
        cancel();
    else if (!std::holds_alternative<core::tui::ResizeEvent>(event))
        // It is there when the field comes back. What it wants to do beyond that has to wait for the user to
        // see it.
        std::ignore = _field.processInput(event);
}

void AgentView::handleQuestion(core::tui::InputEvent const& event)
{
    if (isControlC(event))
    {
        if (_phase != Phase::Waiting)
            cancel();
        else
            handleQuestion(core::tui::KeyEvent { .key = core::tui::KeyCode::Escape });
        return;
    }
    if (std::holds_alternative<core::tui::ResizeEvent>(event))
    {
        drawQuestion();
        return;
    }
    // An Enter that was typed for something else must not allow anything.
    auto const canAllow = _question->topic == Topic::Permission || _question->topic == Topic::Plan;
    if (canAllow && !isCancelKey(event) && _parts.clock.now() - _question->shown < AnswerDelay)
        return;
    auto const result = _question->component.step(event);
    if (!result)
    {
        if (_question->component.stepChangedState())
            drawQuestion();
        return;
    }
    // The answer can lead to the next question.
    _question->screen.clearAndRelease();
    auto const question = std::exchange(_question, nullptr);
    answer(*question, *result);
}

void AgentView::answer(Question const& question, core::tui::QuestionResult const& result)
{
    switch (question.topic)
    {
        case Topic::AgentWantsToKnow:
            writeLine(question.component.config().questionText, {});
            writeLine(result.confirmed ? "> " + withoutControls(result.answer) : "(no answer)", quiet());
            _parts.worker.inbound().push(agent::UserAnswerMessage {
                .requestId = question.request,
                .answer = { .answer = result.confirmed ? result.answer : std::string {},
                            .cancelled = !result.confirmed } });
            beginThinking();
            break;
        case Topic::Permission: answerPermission(question, result); break;
        case Topic::Plan: answerPlan(result); break;
        case Topic::Conversation:
            if (result.confirmed && result.selectedIndex < question.names.size())
            {
                tell(_parts.conversations.load(question.names[result.selectedIndex]));
                _history->setEntries(_parts.conversations.questions());
            }
            drawField();
            break;
    }
}

void AgentView::answerPermission(Question const& question, core::tui::QuestionResult const& result)
{
    // Whatever is not clearly a yes is none.
    auto const isAnswer = result.confirmed
                          && result.selectedIndex < question.component.config().options.size()
                          && result.selectedIndex < PermissionAnswers.size();
    auto const [option, decision, echo] =
        isAnswer ? PermissionAnswers[result.selectedIndex]
                 : PermissionAnswer { .option = {},
                                      .decision = agent::PermissionDecision::Cancelled,
                                      .echo = "Refused" };
    writeLine(echo, quiet());
    _parts.worker.inbound().push(
        agent::PermissionResponseMessage { .requestId = question.request, .decision = decision });
    beginThinking();
}

void AgentView::answerPlan(core::tui::QuestionResult const& result)
{
    auto plan = std::exchange(_plan, std::nullopt);
    auto const chosen = result.confirmed && result.selectedIndex < PlanOptions.size()
                            ? PlanOptions[result.selectedIndex].first
                            : PlanAnswer::Discard;
    switch (chosen)
    {
        case PlanAnswer::Execute:
        case PlanAnswer::CompactFirst:
            startWork(agent::PlanApproveMessage { .plan = *std::move(plan),
                                                  .compactFirst = chosen == PlanAnswer::CompactFirst });
            return;
        case PlanAnswer::Discard: writeLine("The plan is discarded.", quiet()); break;
        case PlanAnswer::Revise:
            writeLine("Say what the plan should be like.", quiet());
            _field.setPlanMode(true);
            break;
    }
    drawField();
}

void AgentView::submit()
{
    auto const text = std::string { withoutSpaces(_field.text()) };
    auto images =
        std::vector<agent::ImageBlock> { _field.attachedImages().begin(), _field.attachedImages().end() };
    _field.clear();
    _screen.clearAndRelease();
    writeLine(std::format("{} {}", _parts.config.promptIndicator, frontend::printableLines(text)), {});
    if (text.starts_with('/'))
    {
        runCommand(std::string_view { text }.substr(1));
        return;
    }
    _field.inputField().addHistory(text);
    _history->addEntry(text);
    send({ .text = text, .planMode = _field.planMode(), .images = std::move(images) });
}

void AgentView::send(agent::UserPromptMessage message)
{
    _parts.prepare();
    message.text = agent::FileReferenceExpander::expand(message.text, _parts.folder).expandedMessage;
    startWork(std::move(message));
}

void AgentView::runCommand(std::string_view line)
{
    auto const name = line.substr(0, line.find(' '));
    auto const* const command = _commands.findCommand(name);
    if (command == nullptr)
    {
        writeLine(std::format("There is no command /{}. See /help", frontend::printable(name)), bad());
        drawField();
        return;
    }
    auto const result = command->execute(withoutSpaces(line.substr(name.size())));
    // Some commands have changed what was said.
    _history->setEntries(_parts.conversations.questions());
    if (auto const* const text = std::get_if<agent::DirectOutput>(&result))
    {
        tell(text->text);
    }
    else if (auto const* const markdown = std::get_if<agent::MarkdownOutput>(&result))
    {
        writeMarkdown(markdown->markdown);
    }
    else if (auto const* const prompt = std::get_if<agent::PromptRewrite>(&result))
    {
        send({ .text = prompt->prompt });
        return;
    }
    else if (auto const* const plan = std::get_if<agent::PlanModeRequest>(&result))
    {
        if (!_parts.config.planMode.enabled)
        {
            writeLine("The settings do not allow plans.", bad());
        }
        else if (!plan->query.empty())
        {
            send({ .text = plan->query, .planMode = true });
            return;
        }
        else
        {
            _field.setPlanMode(true);
            writeLine("Say what to plan.", quiet());
        }
    }
    else if (auto const* const choice = std::get_if<agent::SessionPickerRequest>(&result))
    {
        ask(Topic::Conversation,
            0,
            { .questionText = choice->questionText, .options = choice->options, .allowOther = false });
        _question->names = choice->sessionNames;
        return;
    }
    drawField();
}

void AgentView::startWork(agent::ToAgentMessage message)
{
    _phase = Phase::Working;
    writeLine("(Escape cancels)", quiet());
    beginThinking();
    _parts.worker.inbound().push(std::move(message));
}

void AgentView::cancel()
{
    if (_phase == Phase::Cancelling)
        return;
    _phase = Phase::Cancelling;
    closeQuestion();
    endThinking();
    writeLine("Cancelling…", quiet());
    _parts.worker.cancel();
}

void AgentView::update()
{
    auto messages = std::vector<agent::FromAgentMessage> {};
    _parts.answers.drainTo(messages);
    for (auto const& message: messages)
        std::visit([this](auto const& each) { show(each); }, message);

    if (_question)
        return;
    if (_phase == Phase::Waiting)
    {
        // The hint for Escape, and what completes the text.
        if (_field.escapeHintTimeoutMs() >= 0 || _field.ghostTextTimeoutMs() >= 0)
        {
            _field.flushDeferredUpdates();
            drawField();
        }
    }
    else if (_answer && _answer->isThinking() && _answer->tickSpinner())
    {
        _answer->renderSpinner();
    }
}

std::chrono::milliseconds AgentView::patience() const
{
    if (_phase != Phase::Waiting)
        return WorkInterval;
    auto result = std::chrono::milliseconds { IdleInterval };
    for (auto const due: { _field.escapeHintTimeoutMs(), _field.ghostTextTimeoutMs() })
        if (due >= 0)
            result = std::min(result, std::chrono::milliseconds { due });
    return result;
}

void AgentView::show(agent::TokenMessage const& message)
{
    if (_phase != Phase::Working || _question)
        return;
    if (!_answer)
        beginThinking();
    _answer->feedToken(withoutControls(message.token));
}

void AgentView::show(agent::ThinkingStartMessage const& /*message*/)
{
    // startWork() shows it already.
}

void AgentView::show(agent::ToolStatusMessage const& message)
{
    // The question itself says it.
    if (_phase != Phase::Working || message.call.name == "ask_user")
        return;
    endThinking();
    if (_parts.config.logToolUses)
        writeLine(std::format("{} {}",
                              frontend::printable(message.call.name),
                              frontend::printable(agent::ToolStatusComponent::formatArgsSummary(
                                  message.call.name, message.call.arguments))),
                  marked());
    auto const text = [&](char const* name) {
        auto const found = message.call.arguments.find(name);
        return found != message.call.arguments.end() && found->is_string()
                   ? std::optional { frontend::printableLines(found->get_ref<std::string const&>()) }
                   : std::nullopt;
    };
    // Whoever is asked about it sees what changes.
    if (message.call.name == "edit_file" && message.call.arguments.is_object())
        if (auto const before = text("old_string"), after = text("new_string"); before && after)
            agent::renderDiff(_parts.surface.output(),
                              text("path").value_or("file"),
                              agent::generateUnifiedDiff(*before, *after));
    beginThinking();
}

void AgentView::show(agent::ToolResultMessage const& message)
{
    if (_phase != Phase::Working || message.name == "ask_user" || !_parts.config.logToolUses)
        return;
    endThinking();
    writeLine(std::format("{} {} {}",
                          message.isError ? "✗" : "✓",
                          agent::ToolStatusComponent::formatElapsed(message.duration),
                          message.isError ? "error"
                                          : agent::ToolStatusComponent::formatSize(message.content.size())),
              message.isError ? bad() : quiet());
    beginThinking();
}

void AgentView::show(agent::CompletionMessage const& message)
{
    auto const wasCancelled = _phase == Phase::Cancelling;
    closeQuestion();
    endThinking();
    if (wasCancelled)
    {
        writeLine("Cancelled.", quiet());
    }
    else if (!message.success)
    {
        writeLine("Error: " + frontend::printableLines(message.errorMessage), bad());
    }
    else if (message.turnUsage)
    {
        auto const& usage = *message.turnUsage;
        auto const info = _parts.models.info();
        auto line = std::format("{} in / {} out",
                                agent::formatTokenCount(usage.inputTokens),
                                agent::formatTokenCount(usage.outputTokens));
        if (usage.cacheReadTokens > 0)
            line += std::format(" ({} cached)", agent::formatTokenCount(usage.cacheReadTokens));
        if (auto const cost = agent::estimateCost(usage, info.providerName, info.modelName); cost > 0)
            line += std::format(" ~${:.4f}", cost);
        writeLine(line, quiet());
    }
    if (_plan && message.success && !wasCancelled)
    {
        auto options = std::vector<std::string> {};
        for (auto const& [answer, text]: PlanOptions)
            options.emplace_back(text);
        finishWork();
        ask(Topic::Plan,
            0,
            { .questionText = "Execute this plan?", .options = std::move(options), .allowOther = false });
        return;
    }
    _plan.reset();
    finishWork();
    drawField();
}

void AgentView::show(agent::AskUserRequest const& message)
{
    if (_phase != Phase::Working)
        return;
    endThinking();
    ask(Topic::AgentWantsToKnow,
        message.requestId,
        { .questionText = frontend::printableLines(message.question.text),
          .options = printableAll(message.question.options),
          .multiSelect = message.question.multiSelect,
          .allowOther = message.question.allowOther });
}

void AgentView::show(agent::PermissionRequest const& message)
{
    // The worker knows already that the user wants nothing more.
    if (_phase != Phase::Working)
        return;
    endThinking();
    auto const& prompt = message.prompt;
    // All of it, and as a normal text: a question that is higher than the screen would hide a part.
    if (!prompt.commandPreview.empty())
        writeLine(frontend::printableLines(prompt.commandPreview), {});
    auto options = std::vector<std::string> {};
    for (auto const& each: PermissionAnswers)
        if (each.decision != agent::PermissionDecision::ApprovedForSession
            || agent::canApproveForSession(prompt.riskLevel))
            options.emplace_back(each.option);
    ask(Topic::Permission,
        message.requestId,
        { .questionText = std::format(
              "Allow {}? {}", frontend::printable(prompt.toolName), frontend::printable(prompt.description)),
          .options = std::move(options),
          .allowOther = false });
}

void AgentView::show(agent::PlanGeneratedMessage const& message)
{
    if (_phase != Phase::Working)
        return;
    _plan = message.plan;
    endThinking();
    agent::AgentResponseRenderer { _parts.surface.output() }.renderPlan(printablePlan(message.plan));
}

void AgentView::show(agent::PlanStepStartMessage const& message)
{
    if (_phase != Phase::Working)
        return;
    endThinking();
    writeLine(std::format("Step {} of {}: {}",
                          message.stepIndex + 1,
                          message.totalSteps,
                          frontend::printable(message.description)),
              marked());
    beginThinking();
}

void AgentView::show(agent::PlanStepCompleteMessage const& message)
{
    endThinking();
    if (message.status == agent::PlanStepStatus::Completed)
        writeLine(std::format("✓ step {}", message.stepIndex + 1), quiet());
    else
        writeLine(std::format("✗ step {} failed: {}",
                              message.stepIndex + 1,
                              frontend::printableLines(message.errorMessage)),
                  bad());
}

void AgentView::show(agent::PlanCompleteMessage const& message)
{
    closeQuestion();
    endThinking();
    auto const last = message.plan.steps.empty() ? 0 : message.plan.steps.size() - 1;
    agent::AgentResponseRenderer { _parts.surface.output() }.renderPlanProgress(printablePlan(message.plan),
                                                                                last);
    finishWork();
    drawField();
}

void AgentView::show(agent::TraceEventMessage const& message)
{
    if (!_parts.config.trace.terminal || _phase == Phase::Waiting || _question)
        return;
    endThinking();
    agent::renderTraceEvent(_parts.surface.output(), message.event);
    beginThinking();
}

void AgentView::show(agent::AgentShutdownComplete const& /*message*/)
{
    // This object has asked for it, see withoutWorker().
}

void AgentView::tell(std::string_view text)
{
    if (withoutSpaces(text).empty())
        return;
    _screen.clearAndRelease();
    writeLine(frontend::printableLines(text.substr(0, text.find_last_not_of('\n') + 1)), {});
    if (_phase == Phase::Waiting && !_question)
        drawField();
}

void AgentView::setContext(AgentContext const& context)
{
    _field.setGitBranch(context.gitBranch);
    _field.setProjectPath(context.projectPath);
    _files->setFilePaths(context.filePaths);
    if (_phase == Phase::Waiting && !_question)
        drawField();
}

void AgentView::drawField()
{
    _field.setArea(
        { .x = 0, .y = 0, .width = _parts.surface.columns(), .height = _field.preferredSize().height });
    _screen.draw();
}

void AgentView::ask(Topic topic, std::uint64_t request, core::tui::QuestionConfig config)
{
    _question = std::make_unique<Question>(_parts.surface, topic, request, std::move(config));
    drawQuestion();
    _question->shown = _parts.clock.now();
}

void AgentView::drawQuestion()
{
    _question->component.setArea({ .x = 0,
                                   .y = 0,
                                   .width = _parts.surface.columns(),
                                   .height = _question->component.preferredSize().height });
    _question->screen.draw();
}

void AgentView::closeQuestion()
{
    if (!_question)
        return;
    _question->screen.clearAndRelease();
    _question.reset();
}

void AgentView::beginThinking()
{
    _answer.emplace(_parts.surface.output());
    _answer->begin();
}

void AgentView::endThinking()
{
    if (!_answer)
        return;
    if (_answer->isThinking())
    {
        _parts.surface.output().carriageReturn();
        _parts.surface.output().clearToEndOfLine();
    }
    else
    {
        _answer->end();
    }
    _answer.reset();
}

void AgentView::finishWork()
{
    _phase = Phase::Waiting;
    if (auto const problem = _parts.conversations.keep(); !problem.empty())
        writeLine(frontend::printableLines(problem.substr(0, problem.find_last_not_of('\n') + 1)), bad());
    _screen.releaseCursor();
}

void AgentView::writeLine(std::string_view text, core::tui::Style const& style)
{
    auto& output = _parts.surface.output();
    // The terminal is in a mode in which a line feed alone keeps the column.
    for (auto const line: std::views::split(text, '\n'))
    {
        output.writeText("│ ", marked());
        output.writeText(std::string_view { line }, style);
        output.carriageReturn();
        output.linefeed();
    }
    output.flush();
}

void AgentView::writeMarkdown(std::string_view text)
{
    auto renderer =
        core::tui::MarkdownRenderer { _parts.surface.output(), core::tui::MarkdownRenderer::defaultTheme() };
    renderer.setMaxWidth(_parts.surface.columns());
    renderer.render(withoutControls(text));
    _parts.surface.output().flush();
}

void AgentView::showModel()
{
    _field.setProviderName(_parts.models.provider());
    _field.setModelName(_parts.models.info().modelName);
    _field.setThinkingMode(_parts.models.thinking());
}

void AgentView::withoutWorker(std::function<void()> const& change)
{
    _parts.worker.stop();
    change();
    _parts.worker.start();
}

void AgentView::registerCommands()
{
    agent::registerBuiltinSlashCommands(_commands);

    using Run = std::function<agent::SlashCommandResult(std::string_view)>;

    struct Row
    {
        std::vector<std::string_view> names;
        std::string_view description;
        Run run;
    };

    auto& conversations = _parts.conversations;
    auto const text = [](auto run) {
        return Run { [run](std::string_view argument) {
            return agent::DirectOutput { .text = run(argument) };
        } };
    };
    auto const rows = std::to_array<Row>({
        { .names = { "reset" },
          .description = "Forget the conversation",
          .run = text([&](std::string_view) {
              _parts.permissions.resetApprovals();
              return conversations.forget();
          }) },
        { .names = { "new", "clear" },
          .description = "Save the conversation and start a new one",
          .run = text([&](std::string_view) {
              _parts.permissions.resetApprovals();
              return conversations.startNew();
          }) },
        { .names = { "save", "save-session" },
          .description = "Save the conversation (/save [name])",
          .run = text([&](std::string_view name) { return conversations.save(name); }) },
        { .names = { "load", "load-session" },
          .description = "Go on with a saved conversation (/load [name])",
          .run = [this](std::string_view name) { return chooseConversation(name); } },
        { .names = { "delete", "delete-session" },
          .description = "Delete a saved conversation (/delete <name>)",
          .run = text([&](std::string_view name) { return conversations.remove(name); }) },
        { .names = { "rename" },
          .description = "Give the conversation another name (/rename <name>)",
          .run = text([&](std::string_view name) { return conversations.rename(name); }) },
        { .names = { "list", "sessions" },
          .description = "List the saved conversations",
          .run =
              [&](std::string_view) { return agent::MarkdownOutput { .markdown = conversations.table() }; } },
        { .names = { "tools" },
          .description = "List what the agent can use",
          .run = [this](std::string_view) { return agent::MarkdownOutput { .markdown = toolTable() }; } },
        { .names = { "status" },
          .description = "Show the model and what the conversation has used",
          .run = [this](std::string_view) { return agent::MarkdownOutput { .markdown = status() }; } },
        { .names = { "model" },
          .description = "Choose a model (/model <name>) or list them (/model)",
          .run = [this](std::string_view name) { return chooseModel(name); } },
    });
    for (auto const& row: rows)
        for (auto const name: row.names)
            _commands.registerCommand(std::make_unique<agent::CallbackSlashCommand>(
                std::string { name }, std::string { row.description }, row.run));
}

agent::SlashCommandResult AgentView::chooseConversation(std::string_view name)
{
    if (!name.empty())
        return agent::DirectOutput { .text = _parts.conversations.load(name) };
    auto request = agent::SessionPickerRequest { .questionText = "Which conversation?",
                                                 .options = {},
                                                 .sessionNames = {} };
    for (auto const& each: _parts.conversations.all())
    {
        request.options.push_back(
            std::format("{} ({} turns)", frontend::printable(each.name), each.turnCount));
        request.sessionNames.push_back(each.name);
    }
    if (request.options.empty())
        return agent::DirectOutput { .text = "No conversation has a name yet." };
    return request;
}

agent::SlashCommandResult AgentView::chooseModel(std::string_view name)
{
    auto const provider = _parts.models.provider();
    auto const before = _parts.models.info();
    if (name.empty())
    {
        auto text = std::string {};
        for (auto const& each: agent::allKnownModels())
            text += std::format(
                "{}/{}{}\n",
                each.providerName,
                each.modelName,
                each.providerName == provider && each.modelName == before.modelName ? " (this one)" : "");
        return agent::DirectOutput { .text = text };
    }
    auto const found = agent::findModelByName(name, provider);
    if (!found)
        return agent::DirectOutput { .text = std::format("No model is called '{}'. See /model", name) };
    auto chosen = std::expected<void, std::string> {};
    withoutWorker([&] { chosen = _parts.models.choose(found->providerName, found->modelName); });
    showModel();
    if (!chosen)
        return agent::DirectOutput { .text = chosen.error() };
    return agent::MarkdownOutput { .markdown = agent::formatCapabilityDiff(before, _parts.models.info()) };
}

std::string AgentView::status() const
{
    auto const& session = _parts.session;
    auto const& usage = session.sessionUsage();
    auto const info = _parts.models.info();
    auto const tokens = session.history().estimatedTokenCount();
    auto text = std::string { "| | |\n|:--|:--|\n" };
    auto const row = [&](std::string_view name, auto const& value) {
        text += std::format("| {} | {} |\n", name, value);
    };
    row("Model", std::format("{}/{}", info.providerName, info.modelName));
    row("Turns", session.turnCount());
    row("Tokens in", agent::formatTokenCount(usage.inputTokens));
    row("Tokens out", agent::formatTokenCount(usage.outputTokens));
    row("Tokens from the cache", agent::formatTokenCount(usage.cacheReadTokens));
    row("Context",
        std::format("~{} of {}",
                    agent::formatTokenCount(static_cast<std::int64_t>(tokens)),
                    agent::formatTokenCount(static_cast<std::int64_t>(info.contextSize))));
    if (auto const cost = agent::estimateCost(usage, info.providerName, info.modelName); cost > 0)
        row("Estimated cost", std::format("${:.4f}", cost));
    return text;
}

std::string AgentView::toolTable() const
{
    auto tools = _parts.tools.definitions();
    std::ranges::sort(tools, {}, &agent::ToolDefinition::name);
    auto text = std::string { "| Tool | What it does |\n|:--|:--|\n" };
    for (auto const& tool: tools)
        text += std::format("| {} | {} |\n", tool.name, tool.description);
    return text;
}

} // namespace endo::agentmode
