// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/interactive/InputLine.hpp>
#include <shell/ui/Prompt.hpp>

#include <core/net/EventLoop.hpp>
#include <core/net/IoBackend.hpp>
#include <core/platform/FileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/SignalHandler.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/runtime/TuiRuntime.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

/// @file TerminalInputLine.hpp
/// The input line on the terminal of this process.

namespace endo
{
class History;
class LineLanguage;
class ShellIntegration;
} // namespace endo

namespace endo::interactive
{

/// Draws the prompt on the terminal of this process and reads its keys. Also stops and continues the shell
/// itself when it gets SIGTSTP. Only one can exist, since it handles signals; an engine::InterruptCatcher has
/// to exist already.
class TerminalInputLine final: public InputLine, private core::platform::SignalCallback
{
  public:
    /// What it works with; all of it must outlive this object.
    struct Parts
    {
        LineLanguage& language;                                   ///< Knows the language of the lines.
        History const& history;                                   ///< The earlier lines.
        ShellIntegration const& integration;                      ///< Marks the parts of the prompt.
        core::platform::ProcessEnvironment const& environment;    ///< For the user, their home and `PATH`.
        core::platform::WorkingDirectory const& workingDirectory; ///< For the names of files.
        core::platform::FileSystem const& files;                  ///< Finds programs.
        /// Whether read() can give AgentRequested.
        PromptComponent::AgentKey agentKey = PromptComponent::AgentKey::None;
    };

    /// Prepares the terminal, asks it for its colors, and leaves it in its normal mode.
    /// @param parts What it works with.
    explicit TerminalInputLine(Parts const& parts);
    TerminalInputLine(TerminalInputLine const&) = delete;
    TerminalInputLine(TerminalInputLine&&) = delete;
    TerminalInputLine& operator=(TerminalInputLine const&) = delete;
    TerminalInputLine& operator=(TerminalInputLine&&) = delete;
    ~TerminalInputLine() override;

    /// @return Whether the terminal could be prepared. If not, nobody can type anything.
    [[nodiscard]] bool isReady() const { return _prompt.ready(); }

    /// @return Whether the terminal is dark or light, as far as it says so.
    [[nodiscard]] core::tui::ColorScheme colorScheme() { return _prompt.terminal().colorScheme(); }

    /// @return The terminal, for an AgentMode.
    [[nodiscard]] core::tui::Terminal& terminal() noexcept { return _prompt.terminal(); }

    /// @return What waits for the keys, for an AgentMode. Only after isReady() has given true.
    [[nodiscard]] core::tui::runtime::TuiRuntime& runtime() noexcept { return *_runtime; }

    void takeTerminal() override;

    void dropTypedAhead() override;
    void forgetReadKeys() override;
    void giveTerminal() override;
    void withInterrupt(std::function<void()> const& run) override;
    void print(std::vector<std::string> const& lines) override;
    void draw(PromptLook const& look) override;
    [[nodiscard]] Input read(InputListener& listener) override;
    void remember(std::string const& line) override;

  private:
    /// Has the signals from its start to its end.
    class Signals
    {
      public:
        explicit Signals(core::platform::SignalCallback& callback);
        Signals(Signals const&) = delete;
        Signals(Signals&&) = delete;
        Signals& operator=(Signals const&) = delete;
        Signals& operator=(Signals&&) = delete;
        ~Signals();
    };

    // What ends is collected by commands::Jobs.
    void onSigchld() override {}

    /// Stops the shell, but only at the prompt. While a line runs, the key was meant for that; and built-in
    /// commands, which run in the shell itself, cannot be stopped.
    void onSigtstp() override;

    // Whoever continues the shell does so inside of onSigtstp().
    void onSigcont() override {}

    void setColorScheme(core::tui::ColorScheme scheme);

    Parts _parts;
    Signals _signals;
    Prompt _prompt;
    std::unique_ptr<core::net::IoBackend> _backend;
    std::optional<core::net::EventLoop> _loop;
    std::optional<core::tui::runtime::TuiRuntime> _runtime;
    PromptLook _look;                   ///< What the prompt shows.
    InputListener* _listener = nullptr; ///< Only during read().
    bool _hasTerminal = false;          ///< Whether the terminal is in the mode of the prompt.
};

} // namespace endo::interactive
