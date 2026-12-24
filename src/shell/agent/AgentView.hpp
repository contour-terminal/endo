// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/agent/AgentContext.hpp>
#include <shell/agent/Conversations.hpp>
#include <shell/agent/Models.hpp>

#include <core/Clock.hpp>
#include <core/platform/MessageQueue.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/QuestionComponent.hpp>
#include <core/tui/Screen.hpp>
#include <core/tui/ScreenSurface.hpp>
#include <core/tui/TerminalOutput.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <agent/AgentConfig.hpp>
#include <agent/PermissionManager.hpp>
#include <agent/commands/AgentHistoryProvider.hpp>
#include <agent/commands/FilePathCompleter.hpp>
#include <agent/commands/SlashCommandRegistry.hpp>
#include <agent/session/AgentMessages.hpp>
#include <agent/session/AgentSession.hpp>
#include <agent/session/AgentWorker.hpp>
#include <agent/tools/ToolRegistry.hpp>
#include <agent/ui/AgentInputComponent.hpp>
#include <agent/ui/AgentResponseRenderer.hpp>

/// @file AgentView.hpp
/// What a user sees of an agent and does with it.

namespace endo::agentmode
{

/// Shows a conversation with an agent below the prompt of the shell, and asks the user what the agent may do.
///
/// While the agent works, there is no field for the next message, but what is typed is kept for it. The agent
/// works on the thread of the worker. All of this class belongs to the thread that made it.
class AgentView
{
  public:
    /// What it works with; all of it must outlive this object.
    struct Parts
    {
        core::tui::ScreenSurface& surface;                              ///< The terminal.
        agent::AgentSession& session;                                   ///< Used while the worker waits.
        agent::AgentWorker& worker;                                     ///< Already started.
        core::platform::MessageQueue<agent::FromAgentMessage>& answers; ///< What the worker sends.
        agent::PermissionManager& permissions;                          ///< Forgets with the conversation.
        agent::ToolRegistry const& tools;                               ///< For the list of them.
        Models& models;                                                 ///< To choose one.
        Conversations& conversations;                                   ///< Keeps the conversation.
        agent::AgentConfig const& config;                               ///< The settings.
        std::filesystem::path folder;                                   ///< For the files that `@` names.
        std::function<void()> prepare; ///< Called before each message for the agent. Gives it its context.
        core::IClock const& clock;     ///< Tells how long a question is visible.
    };

    /// How long an answer to a question about a permission does not count after the question has appeared:
    /// what the user types then was meant for something else.
    static constexpr auto AnswerDelay = std::chrono::milliseconds { 400 };

    /// Whether the user stays with the agent.
    enum class Stay : std::uint8_t
    {
        No,
        Yes,
    };

    /// Shows a field for a message.
    /// @param parts What it works with.
    explicit AgentView(Parts parts);
    AgentView(AgentView const&) = delete;
    AgentView(AgentView&&) = delete;
    AgentView& operator=(AgentView const&) = delete;
    AgentView& operator=(AgentView&&) = delete;

    /// Takes the field away. What was said stays on the screen.
    ~AgentView();

    /// Reacts to a key or to another event of the terminal.
    /// @param event The event.
    /// @return Whether the user stays.
    [[nodiscard]] Stay handle(core::tui::InputEvent const& event);

    /// Shows what the agent has sent, and what has changed with the time.
    void update();

    /// @return How long to wait for an event at most before update() is due.
    [[nodiscard]] std::chrono::milliseconds patience() const;

    /// Shows a text for the user above the field.
    /// @param text The text; can have line breaks.
    void tell(std::string_view text);

    /// Shows where the agent works, and completes the names of files.
    /// @param context What was found out about that.
    void setContext(AgentContext const& context);

  private:
    /// What goes on.
    enum class Phase : std::uint8_t
    {
        Waiting,    ///< For a message of the user.
        Working,    ///< The agent works.
        Cancelling, ///< The agent has been told to stop.
    };

    /// What a question is about.
    enum class Topic : std::uint8_t
    {
        AgentWantsToKnow,
        Permission,
        Plan,
        Conversation, ///< Which one to go on with.
    };

    /// A question that the user has not answered yet. It has the place of the field.
    struct Question
    {
        Question(core::tui::ScreenSurface& surface,
                 Topic about,
                 std::uint64_t id,
                 core::tui::QuestionConfig config);

        Topic topic;
        std::uint64_t request;          ///< Its number for the worker, if that asks.
        std::vector<std::string> names; ///< For Topic::Conversation: what the options stand for.
        std::chrono::steady_clock::time_point shown;
        core::tui::QuestionComponent component;
        core::tui::Screen screen;
    };

    // What the user does.
    [[nodiscard]] Stay handleField(core::tui::InputEvent const& event);
    void handleWhileWorking(core::tui::InputEvent const& event);
    void handleQuestion(core::tui::InputEvent const& event);
    void answer(Question const& question, core::tui::QuestionResult const& result);
    void answerPermission(Question const& question, core::tui::QuestionResult const& result);
    void answerPlan(core::tui::QuestionResult const& result);
    void submit();
    void runCommand(std::string_view line);
    void send(agent::UserPromptMessage message);
    void startWork(agent::ToAgentMessage message);
    void cancel();

    // What the agent sends.
    void show(agent::TokenMessage const& message);
    void show(agent::ThinkingStartMessage const& message);
    void show(agent::ToolStatusMessage const& message);
    void show(agent::ToolResultMessage const& message);
    void show(agent::CompletionMessage const& message);
    void show(agent::AskUserRequest const& message);
    void show(agent::PermissionRequest const& message);
    void show(agent::PlanGeneratedMessage const& message);
    void show(agent::PlanStepStartMessage const& message);
    void show(agent::PlanStepCompleteMessage const& message);
    void show(agent::PlanCompleteMessage const& message);
    void show(agent::TraceEventMessage const& message);
    void show(agent::AgentShutdownComplete const& message);

    // Drawing.
    void drawField();
    void ask(Topic topic, std::uint64_t request, core::tui::QuestionConfig config);
    void drawQuestion();
    void closeQuestion();
    void beginThinking();
    void endThinking();
    void finishWork();
    void writeLine(std::string_view text, core::tui::Style const& style);
    void writeMarkdown(std::string_view text);
    void showModel();

    // The commands that begin with a slash.
    void registerCommands();
    [[nodiscard]] agent::SlashCommandResult chooseConversation(std::string_view name);
    [[nodiscard]] agent::SlashCommandResult chooseModel(std::string_view name);
    [[nodiscard]] std::string status() const;
    [[nodiscard]] std::string toolTable() const;

    /// Lets the user choose something about the models while nobody uses them.
    void withoutWorker(std::function<void()> const& change);

    Parts _parts;
    agent::SlashCommandRegistry _commands;
    agent::AgentInputComponent _field;
    agent::AgentHistoryProvider* _history = nullptr; ///< Belongs to the field.
    agent::FilePathCompleter* _files = nullptr;      ///< The same.
    core::tui::Screen _screen;                       ///< Of the field.
    Phase _phase = Phase::Waiting;
    std::unique_ptr<Question> _question;
    std::optional<agent::AgentResponseRenderer> _answer; ///< While the agent thinks or speaks.
    std::optional<agent::Plan> _plan;                    ///< Waits for the user.
};

} // namespace endo::agentmode
