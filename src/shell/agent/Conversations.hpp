// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/agent/Models.hpp>

#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <agent/AgentConfig.hpp>
#include <agent/conversation/ConversationHistoryStore.hpp>
#include <agent/conversation/SessionManager.hpp>
#include <agent/session/AgentSession.hpp>

/// @file Conversations.hpp
/// The conversations with an agent that are kept in a project.

namespace endo::agentmode
{

/// Keeps the current conversation in the folder `.endo` of a project, and others there by their names. What
/// it returns as a text is for the user. Nobody may use the session meanwhile.
class Conversations
{
  public:
    /// @param session The current conversation; must outlive this object.
    /// @param models Which model it is held with; must outlive this object.
    Conversations(agent::AgentSession& session, Models const& models) noexcept:
        _session { &session }, _models { &models }
    {
    }

    /// Sets the project from now on. The current conversation goes on.
    /// @param project Its folder.
    void moveTo(std::filesystem::path const& project);

    /// Continues what was left behind in the project, in a session that has no conversation yet.
    /// @param config What the user wants to continue.
    /// @return What it was, or nothing if the user needs not know.
    std::string resume(agent::SessionConfig const& config);

    /// Keeps the current conversation as it is now.
    /// @return Why that is not possible, or nothing.
    std::string keep();

    /// Forgets the current conversation.
    std::string forget();

    /// Keeps the current conversation by its name, or by one made of its beginning, and starts a new one.
    std::string startNew();

    /// @param name The name to keep the current conversation by; empty for one made of its beginning.
    std::string save(std::string_view name);

    /// @param name The conversation to go on with.
    std::string load(std::string_view name);

    /// @param name The conversation to delete.
    std::string remove(std::string_view name);

    /// @param name The new name of the current conversation.
    std::string rename(std::string_view name);

    /// @return All that have a name, as a table in Markdown.
    [[nodiscard]] std::string table() const;

    /// @return All names, the latest first.
    [[nodiscard]] std::vector<agent::SessionMetadata> all() const;

    /// @return What the user has asked in the current conversation.
    [[nodiscard]] std::vector<std::string> questions() const;

  private:
    [[nodiscard]] agent::SessionMetadata describe(std::string const& name) const;

    /// @return A name that is still free, made of the first question.
    [[nodiscard]] std::string newName() const;

    /// Writes the current conversation.
    /// @return As keep().
    [[nodiscard]] std::string write(std::string const& name) const;

    void clear();

    agent::AgentSession* _session; ///< Never null.
    Models const* _models;         ///< Never null.
    agent::ConversationHistoryStore _unnamed { {} };
    agent::SessionManager _named { {} };
    std::string _name; ///< Of the current one; empty if it has none.
    std::chrono::system_clock::time_point _start;
};

} // namespace endo::agentmode
