// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/agent/AgentContext.hpp>
#include <shell/agent/Conversations.hpp>
#include <shell/agent/Models.hpp>
#include <shell/interactive/AgentMode.hpp>

#include <core/async/Task.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/Terminal.hpp>
#include <core/tui/runtime/TuiRuntime.hpp>

#include <expected>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <agent/AgentConfig.hpp>
#include <agent/session/AgentSession.hpp>
#include <agent/tracing/AgentTracer.hpp>
#include <platform/Process.hpp>

/// @file PromptAgent.hpp
/// The agent at the prompt.

namespace endo::agentmode
{

class AgentView;

/// Lets the user talk to an agent in place of the shell. The conversation goes on when the user comes back,
/// also in another shell in the same folder. What the user has allowed counts until they leave the agent.
class PromptAgent final: public interactive::AgentMode
{
  public:
    /// What it works with; all of it must outlive this object.
    struct Parts
    {
        core::tui::Terminal& terminal;                            ///< Shows the conversation.
        core::tui::runtime::TuiRuntime& runtime;                  ///< Waits for the keys.
        core::platform::WorkingDirectory const& workingDirectory; ///< Where the agent works.
        core::Environment const& environment;                     ///< That of the shell, which the lines get.
        core::platform::FileSystem const& files;                  ///< Has the programs.
        std::optional<std::string> startPath;                     ///< See CommandNames::Parts::startPath.
        platform::ProcessManager& processes;                      ///< Runs what the agent proposes.
        std::optional<std::filesystem::path> endo;                ///< The program of Endo, if it is known.
        std::function<agent::AgentConfig()> loadConfig;           ///< Reads the settings.
        /// Finds the models that the settings allow.
        std::function<std::expected<std::unique_ptr<Models>, std::string>(agent::AgentConfig const&)>
            openModels;
        std::function<bool()> isTerminalGone; ///< Whether there is nobody to talk to any more.
        /// Where to note what happens, as interactive::ShellOptions::agentTrace.
        std::optional<std::string> trace = std::nullopt;
    };

    /// Reads no settings yet, and no credentials.
    /// @param parts What it works with.
    explicit PromptAgent(Parts parts): _parts { std::move(parts) } {}

    void run() override;

  private:
    /// The conversation, from the first time that the user has asked for the agent.
    struct State
    {
        State(agent::AgentConfig settings, std::unique_ptr<Models> choice):
            config { std::move(settings) },
            models { std::move(choice) },
            session { models->model() },
            conversations { session, *models }
        {
        }

        agent::AgentConfig config;
        std::unique_ptr<Models> models; ///< Never null.
        agent::AgentSession session;
        Conversations conversations;
        std::optional<agent::AgentTracer> tracer;
    };

    /// @return Nothing, or why there is no agent.
    [[nodiscard]] std::expected<void, std::string> prepare(std::filesystem::path const& folder);

    /// Opens the file for what happens, if the user wants one.
    /// @return Why it could not be opened, or nothing.
    [[nodiscard]] std::string openTrace();

    /// Shows a line where the prompt was.
    void tell(std::string_view text) const;

    /// Lets the user and the agent talk until the user leaves.
    void talk(std::filesystem::path const& folder, std::string const& news);

    /// Waits for the user and passes on what happens.
    [[nodiscard]] core::async::Task<void> converse(AgentView* view,
                                                   std::function<void()> const* lookForContext);

    Parts _parts;
    std::unique_ptr<State> _state;
    std::future<AgentContext> _context; ///< Found out beside the conversation, since it takes a while.
};

} // namespace endo::agentmode
