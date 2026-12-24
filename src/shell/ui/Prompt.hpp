// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/ui/PromptComponent.hpp>
#include <shell/ui/PromptConfig.hpp>
#include <shell/ui/PromptModule.hpp>

#include <core/async/Task.hpp>
#include <core/platform/Types.hpp>
#include <core/tui/KeyBindings.hpp>
#include <core/tui/Screen.hpp>
#include <core/tui/Terminal.hpp>
#include <core/tui/runtime/TuiRuntime.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace endo
{

namespace detail
{

    /// @brief Row counts of a drawn prompt region, as `emitTransientPrompt` sees it.
    struct TransientGeometry
    {
        int topPad;     ///< Blank padding rows above the aurora/chrome (not part of the marked line).
        int aurora;     ///< Aurora sixel rows between the top padding and the first chrome row (0 when off).
        int chrome;     ///< Chrome rows above the input.
        int inputLines; ///< Number of input lines.
        int cursorLine; ///< Input line the cursor is on.
        int botPad;     ///< Blank padding rows below the input.
    };

    /// @brief Collapses the top of a prompt region for the transient prompt.
    ///
    /// Moves from the cursor's row to the top of the region, clears the top padding rows and, when
    /// the aurora is drawn, deletes its row(s) with a line deletion. The terminal keeps a line's
    /// semantic marks across a deletion, so the OSC 133;A-marked first chrome row moves up into row
    /// `topPad`, where the transient line is then written. Leaves the cursor at column 1 of row
    /// `topPad` (relative to the top of the region).
    /// @param out The terminal output to write to.
    /// @param geometry The row counts of the prompt region being replaced.
    void collapseForTransient(core::tui::TerminalOutput& out, TransientGeometry const& geometry);

    /// @brief Writes the transient prompt's content, one terminal row per command line.
    ///
    /// The first row is the line carrying the OSC 133;A mark. It is never erased across its full width
    /// (tmux drops a line's marks when the whole line is erased): the content is written from
    /// column 1 first, then the rest of the row is cleared with a clear-to-end-of-line. An empty first
    /// row gets a single space so that the clear starts past column 1. A first row whose content
    /// fills the terminal width is not cleared at all: the cursor then waits to wrap on the last
    /// cell, which the clear would erase. Continuation rows carry no mark and are cleared before
    /// they are written.
    /// @param out The terminal output to write to; the cursor must be at column 1 of the first row.
    /// @param mode The transient mode (`Arrow` prefixes the first row with an arrow).
    /// @param inputText The submitted command text.
    /// @param colours The colours of its grapheme clusters, see LineLanguage::coloursOf().
    /// @param columns The terminal width in columns.
    /// @return The number of command lines written (0 for empty input).
    [[nodiscard]] int writeTransientLines(core::tui::TerminalOutput& out,
                                          TransientMode mode,
                                          std::string_view inputText,
                                          std::span<core::tui::HighlightCategory const> colours,
                                          int columns);

    /// @brief Clears the rows of the prompt region below the transient content.
    ///
    /// Leaves the cursor on the row from which the submit handler's line feed keeps the
    /// configured bottom padding below the transient content.
    /// @param out The terminal output to write to; the cursor must be on the first content row.
    /// @param geometry The row counts of the prompt region being replaced.
    /// @param linesWritten The value returned by writeTransientLines(); empty input (0) still
    ///                     occupies the first row.
    void clearBelowTransient(core::tui::TerminalOutput& out,
                             TransientGeometry const& geometry,
                             int linesWritten);

} // namespace detail

// Forward declarations
class CommandResolver;
class History;

/// @brief TUI-based prompt using core::tui::Terminal and core::tui::InputField.
///
/// Provides a rich editing experience with selection, undo/redo, clipboard,
/// and history support via the TUI library. Supports multiline editing with
/// an auto-growing editor region that expands up to 50% of terminal height.
class Prompt
{
  public:
    /// @param language Knows the language of the lines; must outlive this object.
    explicit Prompt(LineLanguage& language);
    ~Prompt();

    /// @brief Ensures terminal initialization has been performed.
    ///
    /// Triggers terminal raw mode and protocol setup if not already done.
    /// Call this before any code that sends terminal queries requiring ECHO off.
    void ensureInitialized();

    /// @brief Returns whether the prompt is ready to accept input.
    [[nodiscard]] bool ready() const;

    /// @brief Makes the prompt ready again after Ctrl+D, if the shell does not end. Does nothing if there is
    /// no terminal any more.
    void continueAfterEof();

    /// @brief Reads a line of input from the user, driven by the coroutine runtime.
    ///
    /// Suspends on the runtime's input awaitable until the user submits (Enter) or
    /// aborts (Ctrl+C/Ctrl+D); the caller drives it with `runtime.blockOn(...)`.
    /// @param runtime The runtime whose input the prompt consumes (must outlive the
    ///        call; passed by pointer because reference coroutine parameters can dangle).
    /// @return The input line, or empty string on EOF/abort.
    [[nodiscard]] core::async::Task<std::string> read(core::tui::runtime::TuiRuntime* runtime);

    /// @brief Sets a callback invoked on every idle wake during `read()`.
    ///
    /// Runs when the wait resumes without an input event — a timeout, a focus
    /// change, or non-input activity such as a finished background job — before
    /// the prompt re-parks (the typed line is preserved). Lets the owner do side
    /// work (e.g. report completed jobs) without the prompt knowing about it.
    /// @param callback The idle callback, or an empty function to clear it.
    void setOnIdle(std::function<void()> callback);

    /// @brief Sets how long read() waits at most until the next idle wake; 60 seconds without a call.
    /// @param wait How long.
    void setLongestWait(std::chrono::milliseconds wait) noexcept { _longestWait = wait; }

    /// @brief Sets what is asked on each idle wake during read(): whether the terminal is gone although its
    ///        input has not ended. Then read() ends and terminalGone() is true.
    /// @param question The question.
    void setHangUpQuestion(std::function<bool()> question) { _hasHungUp = std::move(question); }

    /// @brief Sets what is asked on each idle wake during read(), after the callback of setOnIdle().
    /// @param source Returns lines to show above the prompt, without their ends; empty for none.
    void setNewsSource(std::function<std::vector<std::string>()> source);

    /// @brief Says whether there is an agent to talk to. Before the terminal is initialized.
    /// @param key What its key does. If it starts the mode, read() can end with Action::AgentMode.
    void setAgentKey(PromptComponent::AgentKey key) noexcept { _agentKey = key; }

    /// @brief Sets the prompt string displayed before user input.
    /// @param promptStr The prompt string.
    void setPrompt(std::string_view promptStr);

    /// @brief Adds an entry to the command history.
    /// @param entry The command to add.
    void addHistory(std::string entry);

    /// @brief Handles terminal resize events.
    void onResize();

    /// @brief Displays the prompt without waiting for input.
    ///
    /// Call this before awaiting `read()` to ensure the prompt is visible; `read()`
    /// then drives the input loop through the coroutine runtime.
    void display();

    /// @brief Enables or disables multiline editing mode.
    /// @param enable True to enable multiline editing.
    void setMultilineEnabled(bool enable);

    /// @brief Returns whether multiline editing is enabled.
    [[nodiscard]] bool isMultilineEnabled() const noexcept;

    /// @brief Suspends terminal modes for external command execution.
    ///
    /// Disables raw mode and terminal protocols (CSI u, mouse, bracketed paste)
    /// so that external programs see a normal terminal state.
    /// Call resume() after the command completes.
    void suspend();

    /// @brief Resumes terminal modes after external command execution.
    ///
    /// Re-enables raw mode and terminal protocols.
    void resume();

    /// @brief Sets the prompt configuration (layout, modules, etc.).
    /// @param config The new prompt configuration.
    void setPromptConfig(PromptConfig config);

    /// @brief Returns the current prompt configuration.
    [[nodiscard]] PromptConfig const& promptConfig() const noexcept;

    /// @brief Sets the prompt context (CWD, exit code, etc.) for module evaluation.
    /// @param context The new prompt context.
    void setPromptContext(PromptContext context);

    /// @brief Installs a resolver that evaluates user-defined prompt field callbacks.
    ///
    /// Forwards to the underlying PromptComponent. See
    /// PromptComponent::setDynamicFieldResolver for semantics.
    void setDynamicFieldResolver(PromptComponent::DynamicFieldResolver resolver);

    /// @brief Installs the source of the semantic prompt zone sequences (OSC 133).
    ///
    /// Forwards to the underlying PromptComponent. See PromptComponent::setZoneSequences
    /// for semantics.
    /// @param fn The zone sequence source; an empty function disables all marks.
    void setZoneSequences(PromptZoneSequenceFn fn);

    /// @brief Returns the Terminal for color scheme access.
    [[nodiscard]] core::tui::Terminal& terminal() noexcept { return _terminal; }

    /// @brief Updates the TUI theme used for rendering.
    void setTheme(core::tui::Theme theme);

    /// @brief Returns the GitModule for accessing cached git info.
    [[nodiscard]] GitModule const* gitModule() const noexcept;

    /// @brief Returns the action from the last read() call.
    [[nodiscard]] auto lastAction() const noexcept -> PromptComponent::Action { return _lastAction; }

    /// @brief Whether the terminal's input has ended (it hung up, or its handle closed).
    ///
    /// Set by read() when the runtime reports the end of input. The prompt is then no longer
    /// ready(), and nothing more can be written to or read from the terminal.
    [[nodiscard]] bool terminalGone() const noexcept { return _terminalGone; }

    /// @brief Says that the language has other names or another completer now.
    void languageChanged();

    /// @brief Sets the history source for inline history cycling.
    /// @param history The history object (ownership not transferred).
    void setHistory(History const* history);

    /// @brief Sets the environment provider used for CWD-aware history ranking.
    /// @param env Pointer (not owned) — may outlive the prompt.
    void setEnvironmentProvider(core::platform::ProcessEnvironment const* env);

    /// @brief Sets the working directory used for CWD-aware history ranking.
    /// @param workingDirectory Pointer (not owned) — may outlive the prompt.
    void setWorkingDirectory(core::platform::WorkingDirectory const* workingDirectory);

    /// @brief Sets the filesystem used for required-paths validation in history search.
    /// @param fs Pointer (not owned); nullptr disables validation.
    void setFileSystem(core::platform::FileSystem const* fs);

    /// @brief Sets the command registry used by the command palette.
    /// @param registry Pointer to the registry (caller owns, must outlive this prompt).
    void setCommandRegistry(core::tui::CommandRegistry* registry);

    // ========================================================================
    // Keybindings
    // ========================================================================

    /// @brief Binds a key chord to an edit action.
    /// @param chord The key chord to bind.
    /// @param action The action to execute when the chord is pressed.
    void bindKey(core::tui::KeyChord chord, core::tui::EditAction action);

    /// @brief Removes a keybinding.
    /// @param chord The key chord to unbind.
    void unbindKey(core::tui::KeyChord chord);

    /// @brief Resets all keybindings to defaults.
    void resetKeyBindings();

    /// @brief Replaces all keybindings.
    /// @param bindings The new ones.
    void setKeyBindings(core::tui::KeyBindings bindings);

    /// @brief Returns the current keybindings, which are the defaults as long as nothing was bound.
    ///
    /// Needs no terminal, so a script can list them too.
    [[nodiscard]] core::tui::KeyBindings const& keyBindings() const;

    /// @brief RAII helper for suspend/resume scoping.
    ///
    /// Automatically calls suspend() on construction and resume() on destruction,
    /// ensuring terminal modes are properly restored even if exceptions occur.
    class [[nodiscard]] ScopedSuspend
    {
      public:
        explicit ScopedSuspend(Prompt& prompt) noexcept: _prompt(prompt) { _prompt.suspend(); }

        ~ScopedSuspend() { _prompt.resume(); }

        ScopedSuspend(ScopedSuspend const&) = delete;
        ScopedSuspend& operator=(ScopedSuspend const&) = delete;
        ScopedSuspend(ScopedSuspend&&) = delete;
        ScopedSuspend& operator=(ScopedSuspend&&) = delete;

      private:
        Prompt& _prompt;
    };

  private:
    /// Keys that nobody has read stay for the next line, or for the program that a line starts.
    core::tui::Terminal _terminal { core::tui::TypedAhead::Kept };
    std::unique_ptr<core::tui::Screen> _screen;
    std::unique_ptr<PromptComponent> _promptComponent;
    std::unique_ptr<CommandResolver> _commandResolver;
    LineLanguage& _language; ///< Knows the language of the lines.
    History const* _history = nullptr;
    core::platform::ProcessEnvironment const* _envProvider = nullptr;
    core::platform::WorkingDirectory const* _workingDirectory = nullptr;
    /// The native environment, made only if initialize() runs with no provider injected.
    std::unique_ptr<core::platform::ProcessEnvironment> _nativeEnvProvider;
    core::platform::FileSystem const* _historyFs = nullptr;
    std::string _promptStr = "> ";
    PromptConfig _promptConfig;
    bool _initialized = false;
    bool _aborted = false;
    bool _multilineEnabled = true; ///< Enable multiline editing by default
    PromptComponent::Action _lastAction = PromptComponent::Action::None; ///< Action from last read() call.
    bool _terminalGone = false;            ///< The terminal's input ended; see terminalGone().
    bool _displayDrewCurrentState = false; ///< True when display() already drew the current state.
    std::chrono::milliseconds _longestWait { 60'000 };                     ///< See setLongestWait().
    std::function<bool()> _hasHungUp;                                      ///< See setHangUpQuestion().
    std::function<std::vector<std::string>()> _newsSource;                 ///< See setNewsSource().
    PromptComponent::AgentKey _agentKey = PromptComponent::AgentKey::None; ///< See setAgentKey().
    std::function<void()> _onIdle; ///< Invoked on each idle wake during read() (see setOnIdle).

    /// Dynamic-field resolver cached before `_promptComponent` is created (the Shell
    /// installs it from its constructor, which runs before `initialize()`). It is
    /// forwarded to the component in `initialize()` so that the first render picks up
    /// user-assigned function values on properties like `shell_prompt_indicator`.
    PromptComponent::DynamicFieldResolver _pendingDynamicFieldResolver;
    PromptZoneSequenceFn _pendingZoneSequences; ///< Held until initialize() creates the component.

    void initialize();

    /// @brief Replaces the full prompt with a compact transient indicator before scrolling off.
    /// @param inputText The user's submitted command text.
    /// @param mark What stands behind it, in ASCII; may be empty.
    void emitTransientPrompt(std::string_view inputText, std::string_view mark);

    /// @brief Draws the line for the last time, and goes below it for what follows.
    /// @param mark What to show behind the line, such as `^C`.
    void leaveLine(std::string_view mark = {});
};

/// @brief Emits a dim partial-line indicator (⏎) and moves to a fresh line.
///
/// Called when a command's output did not end with a newline, to visually mark the
/// incomplete line before the next prompt.
/// @param handle Native handle to write to (typically standardOutput()).
/// @param cursorColumn Current cursor column (1-based). No-op if <= 1.
void emitPartialLineIndicator(core::platform::NativeHandle handle, int cursorColumn);

/// @brief The same without knowing the column: starts a fresh line below a partial one, with the mark, and
/// does nothing to an empty line.
/// @param handle Native handle to write to (typically standardOutput()).
/// @param columns The width of the terminal.
void startFreshLine(core::platform::NativeHandle handle, int columns);

} // namespace endo
