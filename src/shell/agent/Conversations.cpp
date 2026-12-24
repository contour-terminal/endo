// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/Conversations.hpp>

#include <format>
#include <tuple>
#include <utility>

#include <agent/context/FileReferenceExpander.hpp>

namespace endo::agentmode
{

namespace
{
    /// @return Why something cannot be the name of a conversation, which is also that of its file; or
    /// nothing.
    std::string whyNoName(std::string_view name)
    {
        if (name.empty() || name.starts_with('.')
            || name.find_first_of(std::string_view { "/\\:\0", 4 }) != std::string_view::npos)
            return std::format("'{}' cannot be the name of a conversation.\n", name);
        return {};
    }

    /// @return The tokens of a conversation, in thousands.
    std::int64_t thousandTokensOf(agent::SessionMetadata const& description)
    {
        return (description.tokenUsage.inputTokens + description.tokenUsage.outputTokens) / 1000;
    }
} // namespace

void Conversations::moveTo(std::filesystem::path const& project)
{
    _unnamed = agent::ConversationHistoryStore { project / ".endo" / "agent-history.json" };
    _named = agent::SessionManager { project / ".endo" };
}

std::string Conversations::resume(agent::SessionConfig const& config)
{
    if (config.autoResume)
        if (auto const last = _named.lastActiveSession(); !last.empty() && whyNoName(last).empty())
            if (_named.sessionExists(last))
            {
                auto loaded = load(last);
                return config.showResumeContext ? loaded : std::string {};
            }
    if (auto messages = _unnamed.load(); messages && !messages->empty())
        _session->loadPersistedMessages(*std::move(messages));
    return {};
}

std::string Conversations::keep()
{
    if (auto const saved = _unnamed.save(_session->history().messages()); !saved)
        return std::format("The conversation was not kept: {}\n", saved.error().message);
    return _name.empty() ? std::string {} : write(_name);
}

std::string Conversations::forget()
{
    clear();
    return "Conversation cleared.\n";
}

std::string Conversations::startNew()
{
    auto kept = std::string {};
    if (_session->turnCount() > 0)
    {
        auto const name = _name.empty() ? newName() : _name;
        if (auto const problem = write(name); !problem.empty())
            return problem;
        kept = std::format("Conversation saved as '{}'. ", name);
    }
    clear();
    return kept + "This is a new one.\n";
}

std::string Conversations::save(std::string_view name)
{
    auto const chosen = name.empty() ? newName() : std::string { name };
    if (auto const problem = whyNoName(chosen); !problem.empty())
        return problem;
    if (auto const problem = write(chosen); !problem.empty())
        return problem;
    _name = chosen;
    return std::format("Conversation saved as '{}'.\n", _name);
}

std::string Conversations::load(std::string_view name)
{
    if (auto const problem = whyNoName(name); !problem.empty())
        return problem;
    auto loaded = _named.loadSession(name);
    if (!loaded)
        return std::format("The conversation was not loaded: {}\n", loaded.error().message);
    auto& [description, messages] = *loaded;
    _session->reset();
    _session->loadPersistedMessages(std::move(messages));
    _name = name;
    _start = description.createdAt;
    _named.setLastActiveSession(name);
    return std::format("Conversation '{}' goes on ({} turns, ~{}k tokens).\n",
                       name,
                       description.turnCount,
                       thousandTokensOf(description));
}

std::string Conversations::remove(std::string_view name)
{
    if (auto const problem = whyNoName(name); !problem.empty())
        return problem;
    if (auto const removed = _named.removeSession(name); !removed)
        return std::format("The conversation was not deleted: {}\n", removed.error().message);
    if (_name == name)
    {
        _name.clear();
        _start = {};
        _named.clearLastActiveSession();
    }
    return std::format("Conversation '{}' deleted.\n", name);
}

std::string Conversations::rename(std::string_view name)
{
    if (auto const problem = whyNoName(name); !problem.empty())
        return problem;
    if (_name.empty())
        return _named.sessionExists(name) ? std::format("There is a conversation '{}' already.\n", name)
                                          : save(name);
    if (auto const renamed = _named.renameSession(_name, name); !renamed)
        return std::format("The conversation was not renamed: {}\n", renamed.error().message);
    _name = name;
    _named.setLastActiveSession(name);
    return std::format("Conversation renamed to '{}'.\n", name);
}

std::string Conversations::table() const
{
    auto const conversations = all();
    if (conversations.empty())
        return "No conversation has a name yet.\n";
    auto text = std::string {
        "| Name | Turns | Tokens | Last change (UTC) |\n|:-----|------:|-------:|:--------|\n"
    };
    for (auto const& each: conversations)
        text += std::format("| {}{} | {} | ~{}k | {:%F %H:%M} |\n",
                            each.name,
                            each.name == _name ? " (this one)" : "",
                            each.turnCount,
                            thousandTokensOf(each),
                            std::chrono::floor<std::chrono::minutes>(each.updatedAt));
    return text;
}

std::vector<agent::SessionMetadata> Conversations::all() const
{
    return _named.listSessions().value_or(std::vector<agent::SessionMetadata> {});
}

std::vector<std::string> Conversations::questions() const
{
    auto result = std::vector<std::string> {};
    for (auto const& message: _session->history().messages())
        if (message.role == agent::Role::User)
            if (auto text = agent::FileReferenceExpander::stripExpansions(message.textContent());
                !text.empty())
                result.push_back(std::move(text));
    return result;
}

agent::SessionMetadata Conversations::describe(std::string const& name) const
{
    auto const now = std::chrono::system_clock::now();
    return { .name = name,
             .createdAt = _start == std::chrono::system_clock::time_point {} ? now : _start,
             .updatedAt = now,
             .provider = _models->provider(),
             .model = _models->info().modelName,
             .turnCount = _session->turnCount(),
             .tokenUsage = _session->sessionUsage() };
}

std::string Conversations::newName() const
{
    auto const asked = questions();
    return _named.generateSessionName(asked.empty() ? std::string_view { "untitled" }
                                                    : std::string_view { asked.front() });
}

std::string Conversations::write(std::string const& name) const
{
    if (auto const saved = _named.saveSession(name, _session->history().messages(), describe(name)); !saved)
        return std::format("The conversation was not saved: {}\n", saved.error().message);
    _named.setLastActiveSession(name);
    return {};
}

void Conversations::clear()
{
    _session->reset();
    std::ignore = _unnamed.remove();
    _named.clearLastActiveSession();
    _name.clear();
    _start = {};
}

} // namespace endo::agentmode
