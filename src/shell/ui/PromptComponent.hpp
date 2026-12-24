// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/ShellIntegrationSequences.hpp>
#include <shell/ui/LineLanguage.hpp>
#include <shell/ui/PromptConfig.hpp>
#include <shell/ui/PromptModule.hpp>

#include <core/platform/FileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>
#include <core/tui/CommandPalettePopup.hpp>
#include <core/tui/CommandRegistry.hpp>
#include <core/tui/CompletionPopup.hpp>
#include <core/tui/Component.hpp>
#include <core/tui/FuzzyPickerPopup.hpp>
#include <core/tui/InputField.hpp>
#include <core/tui/TextDecorator.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace endo
{

class CommandResolver;
class GitModule;
class History;

/// @brief Returns the escape sequence that opens a semantic prompt zone, or "" to mark none.
using PromptZoneSequenceFn = std::function<std::string(shellintegration::PromptZone)>;

/// @brief A styled prompt component for the shell.
///
/// PromptComponent renders an OpenCode-inspired prompt with:
/// - A soft blue left bar
/// - A gray background
/// - Prompt text on the first line
/// - Continuation indicators on subsequent lines
/// - An embedded InputField for text editing
/// - A CompletionPopup for autocompletion
///
/// This component is designed to work with Screen's Inline viewport mode,
/// rendering at the current cursor position and growing downward.
class PromptComponent: public core::tui::Component
{
  public:
    /// @param language Knows the language of the line; must outlive this object.
    explicit PromptComponent(LineLanguage& language);
    ~PromptComponent() override = default;

    // --- Component Interface ---

    void render(core::tui::Canvas& canvas) override;

    [[nodiscard]] bool focusable() const override { return true; }

    /// @brief PromptComponent uses I-beam cursor when focused.
    [[nodiscard]] core::tui::CursorShape cursorShape() const override
    {
        return core::tui::CursorShape::SteadyBar;
    }

    [[nodiscard]] core::tui::Size preferredSize() const override;

    // --- Prompt-specific API ---

    /// @brief Sets the prompt string displayed before user input.
    void setPrompt(std::string_view prompt);

    /// @brief Returns the current prompt string.
    [[nodiscard]] std::string_view prompt() const noexcept { return _promptStr; }

    /// @brief Returns the current input text.
    [[nodiscard]] std::string_view text() const noexcept { return _inputField.text(); }

    /// @brief Clears the input field and invalidates caches.
    void clear()
    {
        _inputField.clear();
        _moduleCache.clear();
        _pendingChanges = ModuleSensitivity::ContextChange;
        _lastModuleInput.clear();
        _highlightCacheText.clear();
        _highlightCacheMap.clear();
        _diagnosticsPendingSince.reset();
        _ghostTextDirty = false;
        _completionPopupDirty = false;
        _ghostTextPendingSince.reset();
        _suggestCacheText.clear();
        _suggestCacheResult.reset();
        _exitHintVisible = false;
    }

    /// @brief Adds an entry to the command history.
    void addHistory(std::string entry) { _inputField.addHistory(std::move(entry)); }

    /// @brief Enables or disables multiline editing mode.
    void setMultiline(bool enable) { _inputField.setMultiline(enable); }

    /// @brief Returns whether multiline mode is enabled.
    [[nodiscard]] bool isMultiline() const noexcept { return _inputField.isMultiline(); }

    /// @brief Says that the language has other names or another completer now, so that nothing that was found
    /// out about the text before counts any more.
    void languageChanged();

    /// @brief Function that produces the ghost-text suggestion suffix for the given input.
    /// @param text   The current input buffer.
    /// @param cursor The cursor byte offset within @p text.
    /// @return The suggestion suffix to display as ghost text, or nullopt for none.
    using SuggestFn = std::function<std::optional<std::string>(std::string_view text, std::size_t cursor)>;

    /// @brief Injects the ghost-text suggestion source, decoupling ghosting from the full Completer.
    ///
    /// When set, this function is used to compute ghost text instead of the injected Completer.
    /// This is the seam tests use to drive the ghost-text lifecycle deterministically without
    /// constructing a real Completer. Passing an empty function restores Completer-backed behaviour.
    /// @param fn The suggestion function, or an empty function to fall back to the Completer.
    void setSuggestFn(SuggestFn fn) { _suggestFn = std::move(fn); }

    /// @brief Installs the source of the semantic prompt zone sequences (OSC 133).
    ///
    /// Each render places them as row marks: the first prompt row gets `Start` (after
    /// beginNewPrompt()) or `Prompt`, every later row through the last input row gets
    /// `Continuation`, every input row gets `Input` at inputTextStartColumn(), and a drawn
    /// right prompt gets `RightPrompt`. A zone whose sequence is empty is not marked.
    /// @param fn The zone sequence source; an empty function disables all marks.
    void setZoneSequences(PromptZoneSequenceFn fn) { _zoneSequences = std::move(fn); }

    /// @brief Makes the next render mark the first prompt row `Start` instead of `Prompt`.
    ///
    /// Called once per drawn prompt (a new prompt, or a Ctrl+L redraw); that render clears it,
    /// so repaints of the same prompt never announce a second prompt start.
    void beginNewPrompt() noexcept { _newPromptPending = true; }

    /// @brief Returns the component column at which the input text starts on each input row.
    [[nodiscard]] int inputTextStartColumn() const noexcept;

    /// @brief Sets the command resolver for tooltip display.
    void setCommandResolver(CommandResolver* resolver) { _commandResolver = resolver; }

    /// @brief Sets the history source for inline history cycling.
    void setHistory(History const* history) { _history = history; }

    /// @brief Sets the environment used to read $HOME when querying history with CWD-aware ranking.
    void setEnvironmentProvider(core::platform::ProcessEnvironment const* env) { _envProvider = env; }

    /// @brief Sets the working directory history queries rank against.
    void setWorkingDirectory(core::platform::WorkingDirectory const* workingDirectory)
    {
        _workingDirectory = workingDirectory;
    }

    /// @brief Sets the filesystem used for required-paths validation in history search.
    /// Pass nullptr to disable validation.
    void setFileSystem(core::platform::FileSystem const* fs) { _historyFs = fs; }

    /// @brief Handles input events dispatched by Screen (mouse events).
    ///
    /// Translates component-relative mouse coordinates to InputField buffer coordinates
    /// and delegates to InputField::handleMouse().
    /// @param event The input event to process (only MouseEvent is handled).
    /// @return Handled if the mouse event changed state, Ignored otherwise.
    [[nodiscard]] core::tui::EventResult onEvent(core::tui::InputEvent const& event) override;

    /// @brief Called when the user hovers over this component after the hover delay.
    ///
    /// Returns tooltip content for diagnostics, language hover info, or command tooltips.
    /// Coordinates are component-relative (0-based).
    [[nodiscard]] std::optional<core::tui::HoverResult> onHover(int x, int y) override;

    /// @brief Returns whether the completion popup is visible.
    [[nodiscard]] bool completionVisible() const noexcept { return _completionPopup.visible(); }

    /// @brief Sets the clipboard callback for copy operations.
    void setClipboardCallback(core::tui::InputField::ClipboardCallback callback)
    {
        _inputField.setClipboardCallback(std::move(callback));
    }

    /// @brief Sets the prompt configuration (layout, modules, separator, etc.).
    /// @param config The new prompt configuration.
    void setPromptConfig(PromptConfig config);

    /// @brief Returns the current prompt configuration.
    [[nodiscard]] PromptConfig const& promptConfig() const noexcept { return _config; }

    /// @brief Sets the prompt context (CWD, exit code, etc.) for module evaluation.
    /// @param context The new prompt context.
    void setPromptContext(PromptContext context);

    /// @brief Resolver used to evaluate dynamic prompt field callbacks.
    ///
    /// When the user assigns a function value to `shell_prompt_indicator` (or future
    /// dynamic fields), the prompt config stores the function's name. During render,
    /// PromptComponent calls this resolver to obtain the current string value.
    /// Returns std::nullopt to fall back to the static field value.
    using DynamicFieldResolver = std::function<std::optional<std::string>(std::string const& fnName)>;

    /// @brief Installs a resolver that evaluates user-defined prompt callbacks.
    /// Called by Shell during construction. No-op if never set — falls back to static config.
    void setDynamicFieldResolver(DynamicFieldResolver resolver)
    {
        _dynamicFieldResolver = std::move(resolver);
    }

    /// @brief Returns ms until next module refresh, or -1 if no module needs refresh.
    [[nodiscard]] int moduleRefreshTimeoutMs() const;

    /// @brief Returns ms until diagnostics debounce fires, or -1 if no diagnostics pending.
    [[nodiscard]] int diagnosticsTimeoutMs() const;

    /// @brief Returns ms until ghost text debounce fires, or -1 if not pending.
    [[nodiscard]] int ghostTextTimeoutMs() const;

    /// @brief Returns ms until exit hint expires, or -1 if no hint is active.
    [[nodiscard]] int exitHintTimeoutMs() const;

    /// @brief Flushes deferred ghost text and completion popup updates.
    /// Call once per event batch, before drawing.
    void flushDeferredUpdates();

    /// @brief Does what is due while nothing is typed: the deferred updates, and the modules whose time has
    /// come, such as a clock.
    /// @return Whether the next render() shows something else than the last one. If not, nothing needs to be
    /// drawn, so a prompt that waits writes nothing.
    [[nodiscard]] bool updateWhileWaiting();

    /// @brief Says that the next render() differs for a reason that updateWhileWaiting() cannot see, such as
    /// a theme that the screen was given.
    void markStale() noexcept { _isStale = true; }

    /// @brief Sets the terminal focus state for visual feedback.
    ///
    /// When unfocused, prompt chrome (left bar, separators) is dimmed
    /// to indicate the terminal is inactive.
    /// @param focused True if terminal has focus, false otherwise.
    void setTerminalFocused(bool focused) noexcept;

    /// @brief Returns whether the terminal is currently focused.
    [[nodiscard]] bool isTerminalFocused() const noexcept { return _terminalFocused; }

    /// @brief Returns the InputField for direct access.
    [[nodiscard]] core::tui::InputField& inputField() noexcept { return _inputField; }

    [[nodiscard]] core::tui::InputField const& inputField() const noexcept { return _inputField; }

    /// @brief Returns the GitModule for accessing cached git info.
    [[nodiscard]] GitModule const* gitModule() const noexcept;

    /// @brief Returns the number of chrome lines above input (info line, box frame, etc.).
    [[nodiscard]] int chromeHeight() const noexcept;

    /// @brief Returns the number of rows reserved for the aurora sixel fade (0 or 1).
    [[nodiscard]] int auroraFadeHeight() const noexcept;

    /// @brief Returns the number of blank rows above the prompt (`shell_prompt_spacing`).
    [[nodiscard]] int topPadding() const noexcept;

    /// @brief Returns the number of bottom padding rows.
    [[nodiscard]] int bottomPadding() const noexcept;

    /// @brief Returns the row offset of the cursor from the top of the component.
    [[nodiscard]] int cursorRowFromTop() const noexcept;

    /// @brief Returns the CompletionPopup for direct access.
    [[nodiscard]] core::tui::CompletionPopup& completionPopup() noexcept { return _completionPopup; }

    [[nodiscard]] core::tui::CompletionPopup const& completionPopup() const noexcept
    {
        return _completionPopup;
    }

    /// @brief Returns the CommandPalettePopup for direct access.
    [[nodiscard]] core::tui::CommandPalettePopup& commandPalette() noexcept { return _commandPalette; }

    /// @brief Sets the command registry used by the command palette.
    /// @param registry Pointer to the registry (caller owns, must outlive PromptComponent).
    void setCommandRegistry(core::tui::CommandRegistry* registry) { _commandRegistry = registry; }

    /// @brief Takes and clears any pending completion errors for display.
    /// @return Formatted error messages from the last completion attempt.
    [[nodiscard]] std::vector<std::string> takePendingCompletionErrors();

    /// @brief Returns whether there are pending completion errors to display.
    [[nodiscard]] bool hasPendingCompletionErrors() const noexcept;

    /// @brief Result of processing input.
    enum class Action // NOLINT(performance-enum-size)
    {
        None,           ///< No action needed.
        Changed,        ///< Content changed, re-render needed.
        Submit,         ///< User submitted input.
        Abort,          ///< User aborted (Ctrl+C).
        Eof,            ///< User pressed Ctrl+D on empty line.
        ClearScreen,    ///< User requested screen clear (Ctrl+L).
        CommandPalette, ///< User pressed Ctrl+Shift+P to open the command palette.
        NewPrompt,      ///< User requested a new prompt without executing current input.
        AgentMode,      ///< User pressed the key for the agent, see AgentKey.
    };

    /// @brief What the key `#` in an empty line and InputFieldAction::AgentMode do.
    enum class AgentKey : std::uint8_t
    {
        None,       ///< `#` is a character as any other.
        StartsMode, ///< They give Action::AgentMode.
    };

    /// @param key What the key for the agent does.
    void setAgentKey(AgentKey key) noexcept { _agentKey = key; }

    /// @brief Processes an input event and returns the action.
    [[nodiscard]] Action processInput(core::tui::InputEvent const& event);

  private:
    core::tui::InputField _inputField;
    /// @return Whether an event is Ctrl+C where it copies nothing, so that it gives up the line.
    [[nodiscard]] bool givesUp(core::tui::InputEvent const& event) const;

    core::tui::CompletionPopup _completionPopup;
    core::tui::CommandPalettePopup _commandPalette;
    core::tui::FuzzyPickerPopup _fuzzyFileFinder;
    core::tui::CommandRegistry* _commandRegistry = nullptr;
    LineLanguage& _language; ///< Knows the language of the line.
    SuggestFn _suggestFn;    ///< Optional injected ghost-text source; overrides _language when set.
    PromptZoneSequenceFn _zoneSequences; ///< Source of the semantic prompt zone marks (none when empty).
    bool _newPromptPending = false;      ///< Next render marks the first prompt row `Start`.
    bool _isStale = false;               ///< Whether something has changed since the last render.
    int _rightRoom = 0;                  ///< Columns that the last render had for the modules on the right.
    bool _terminalFocused = true;        ///< Terminal focus state for visual dimming.
    CommandResolver* _commandResolver = nullptr;
    History const* _history = nullptr;
    core::platform::ProcessEnvironment const* _envProvider = nullptr;
    core::platform::WorkingDirectory const* _workingDirectory = nullptr;
    core::platform::FileSystem const* _historyFs = nullptr;
    std::string _promptStr = "> ";

    // Prompt theming
    PromptConfig _config;                       ///< Layout and module configuration.
    PromptContext _context;                     ///< Current shell context for module evaluation.
    DynamicFieldResolver _dynamicFieldResolver; ///< Resolver for user-defined prompt callbacks.

    /// Cached results from user-defined prompt callbacks, keyed by F# function name.
    /// Render is invoked on every keystroke for features like ghost text; invoking user
    /// callbacks each time would compile+run the AST N times per second. This cache
    /// holds the last resolved string per callback and is cleared on every context
    /// change (CWD / exit code / duration), which matches user expectations for when
    /// the indicator and colors should update.
    std::unordered_map<std::string, std::string> _dynamicCallbackCache;

    std::unordered_map<std::string, std::unique_ptr<PromptModule>> _modules; ///< Module registry.

    /// @brief Evaluates a user callback, using the per-render cache. Returns std::nullopt
    /// if the resolver is not installed or the callback failed.
    [[nodiscard]] std::optional<std::string> evaluateDynamicCallback(std::string const& fnName);

    /// @brief Initializes the module registry with all available modules.
    void initializeModules();

    /// @brief Selectively re-evaluates modules affected by the given change flags.
    void updateModuleCache(std::vector<std::string> const& moduleNames,
                           ModuleSensitivity changedFlags,
                           bool timerExpired);

    /// @brief Evaluates the modules that have changed, or whose time has come.
    void refreshModules(bool timerExpired);

    /// @return The columns that @p modules take, with a space between two.
    [[nodiscard]] static int widthOf(std::vector<PromptSegments> const& modules);

    /// @brief The segments of the modules that are on the screen: those on the right only if they fit.
    [[nodiscard]] PromptSegments shownModules() const;

    /// @brief Builds a flat segment vector from the per-module cache (for layout engine).
    [[nodiscard]] std::vector<PromptSegments> buildModuleVector(
        std::vector<std::string> const& moduleNames) const;

    // Style constants
    static constexpr int HorizontalMargin = 1; // NOLINT(readability-identifier-naming) Left and right margin
    static constexpr int LeftBarWidth = 1;     // NOLINT(readability-identifier-naming)
    static constexpr int PaddingAfterBar = 1;  // NOLINT(readability-identifier-naming)

    /// @brief Translates a component-relative MouseEvent to InputField buffer coordinates
    /// and delegates to InputField::handleMouse().
    /// @param mouse The mouse event with component-relative 1-based coordinates.
    /// @return The InputFieldAction resulting from the mouse event.
    [[nodiscard]] core::tui::InputFieldAction handleMouseEvent(core::tui::MouseEvent const& mouse);

    /// @brief Returns the effective left bar width (2 for Rounded separator with ─, 1 otherwise).
    [[nodiscard]] int leftBarWidth() const noexcept
    {
        return (_config.separator == SeparatorStyle::Rounded) ? 2 : LeftBarWidth;
    }

    /// @brief Places this frame's semantic prompt zone marks (see setZoneSequences()).
    /// @param canvas The canvas being rendered.
    /// @param rightPromptColumn Column of the drawn right prompt, or nullopt when none was drawn.
    void markPromptZones(core::tui::Canvas& canvas, std::optional<int> rightPromptColumn);

    /// @brief Returns the prompt text the input field draws: the dynamic indicator's value from
    /// the last render when one is configured, the static prompt string otherwise.
    [[nodiscard]] std::string_view drawnPromptText() const noexcept
    {
        return _context.indicatorOverride ? std::string_view { *_context.indicatorOverride }
                                          : std::string_view { _promptStr };
    }

    /// @brief Calculates the width of the prompt prefix (bar + padding + prompt text).
    [[nodiscard]] int promptWidth() const;

    /// @brief Calculates display width of a string.
    [[nodiscard]] static int displayWidth(std::string_view text);

    // Completion helpers
    void updateGhostText();
    void triggerCompletion(bool forceShowPopup);
    void updateCompletionPopup();
    void insertCompletion(std::string_view text);

    /// @brief Hides the completion popup, command palette, fuzzy file finder, and resets history search mode.
    void dismissPopup();

    /// @brief Opens the fuzzy file finder popup with recursive file paths from CWD.
    void triggerFuzzyFileFinder();

    // History search (Ctrl+R)
    bool _historySearchMode = false; ///< True when popup shows history entries instead of completions.

    /// @brief Populates the completion popup with fuzzy-searched history entries.
    void triggerHistorySearch();

    /// @brief Re-filters history search popup with updated input text.
    void updateHistorySearchPopup();

    // Tooltip helpers
    /// @brief Gets the command at a screen column position (if any).
    /// @param screenColumn The screen column (0-based).
    /// @return The command string if hovering over command position.
    [[nodiscard]] std::optional<std::string> getCommandAtColumn(int screenColumn) const;

    /// @brief Gets the bounds (start/end column) of the command token.
    /// @return Pair of (start, end) columns in screen coordinates.
    [[nodiscard]] std::pair<int, int> getCommandBounds() const;

    // Per-module evaluation cache (selective re-evaluation by sensitivity flags)
    struct ModuleCacheEntry
    {
        PromptSegments segments;
        bool visible = false;
        bool evaluated = false; ///< Has been evaluated at least once.
    };

    std::unordered_map<std::string, ModuleCacheEntry> _moduleCache;       ///< Per-module cached results.
    std::vector<PromptSegments> _cachedInfoModules;                       ///< Flat vector for layout engine.
    std::vector<PromptSegments> _cachedRightModules;                      ///< Flat vector for layout engine.
    ModuleSensitivity _pendingChanges = ModuleSensitivity::ContextChange; ///< Initial: evaluate all.
    std::string _lastModuleInput;                                         ///< Input at last evaluation.

    // Syntax highlighting cache (avoids re-tokenizing on every render)
    std::string _highlightCacheText; ///< Input text that _highlightCacheMap corresponds to.
    std::vector<core::tui::HighlightCategory> _highlightCacheMap; ///< Cached per-grapheme highlight map.

    /// @brief Text decorator that provides syntax highlighting, error underlines, and aurora backgrounds.
    ///
    /// Populated before each render frame and passed to InputField via setTextDecorator().
    /// Uses per-grapheme highlight map and error map, plus per-column aurora background.
    class PromptTextDecorator: public core::tui::TextDecorator
    {
      public:
        std::vector<core::tui::HighlightCategory> const* highlightMap = nullptr; ///< Per grapheme.
        std::vector<bool> const* errorMap = nullptr;                ///< Per-grapheme error flags.
        std::vector<core::tui::RgbColor> const* bgColors = nullptr; ///< Aurora gradient (per display col).
        core::tui::RgbColor flatBg {};                              ///< Fallback background color.
        bool transparentBg = false;                                 ///< True when background is transparent.
        int bgOffset = 0;                                           ///< Column offset into bgColors.
        core::tui::Theme const* theme = nullptr;

        [[nodiscard]] auto foreground(core::tui::TextPosition pos) const
            -> std::optional<core::tui::RgbColor> override;
        [[nodiscard]] auto underline(core::tui::TextPosition pos) const
            -> std::optional<UnderlineDecoration> override;
        [[nodiscard]] auto background(int displayCol) const -> std::optional<core::tui::RgbColor> override;
    };

    PromptTextDecorator _decorator; ///< Decorator instance, populated per render frame.

    // Deferred update flags (set during batch, flushed once before draw)
    bool _ghostTextDirty = false;       ///< Ghost text needs recomputation.
    bool _completionPopupDirty = false; ///< Completion popup needs re-filtering.

    // Ghost text debounce timer
    std::optional<std::chrono::steady_clock::time_point> _ghostTextPendingSince;
    // NOLINTNEXTLINE(readability-identifier-naming)
    static constexpr auto GhostTextDebounceMs = std::chrono::milliseconds(100);

    // suggest() result cache (avoids repeated filesystem/history lookups)
    std::string _suggestCacheText;                  ///< Input text the cache corresponds to.
    std::optional<std::string> _suggestCacheResult; ///< Cached suggestion (nullopt = no suggestion).

    // Diagnostics cache for parse error underlines
    std::vector<bool> _errorMap; ///< Per-grapheme error flags for current input.
    std::vector<LineMistake> _diagnostics;
    std::string _diagnosticsContent; ///< Input text that _diagnostics corresponds to.

    // Diagnostics debounce timer
    std::optional<std::chrono::steady_clock::time_point> _diagnosticsPendingSince;
    // NOLINTNEXTLINE(readability-identifier-naming)
    static constexpr auto DiagnosticsDebounceMs = std::chrono::milliseconds(300);

    /// @brief Recomputes diagnostics if the input text has changed.
    void updateDiagnostics();

    /// @brief Finds a diagnostic at the given 0-based source position.
    /// @param line The 0-based line number.
    /// @param character The 0-based character (codepoint) index.
    /// @return The diagnostic at that position, or std::nullopt.
    [[nodiscard]] std::optional<LineMistake> diagnosticAt(int line, int character) const;

    /// @brief Converts screen coordinates to a 0-based source position.
    /// @param x The screen column (component-relative).
    /// @param y The screen row (component-relative, = line index).
    /// @return The corresponding source position, or std::nullopt if outside text.
    [[nodiscard]] std::optional<TextPlace> screenToSourcePosition(int x, int y) const;

    // Module auto-refresh deadline
    std::optional<std::chrono::steady_clock::time_point> _nextModuleRefresh;

    /// @brief Computes the next refresh deadline from active module intervals.
    /// @return The earliest deadline, or std::nullopt if no module needs refresh.
    [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> computeModuleRefreshDeadline() const;

    // Double-Tab detection
    std::chrono::steady_clock::time_point _lastTabTime;
    std::string
        _textAfterTab; ///< The input behind the last Tab. If it is another now, the next is no second.
    // NOLINTNEXTLINE(readability-identifier-naming)
    static constexpr auto DoubleTabThreshold = std::chrono::milliseconds(400);

    // Ctrl+D exit confirmation state
    std::chrono::steady_clock::time_point _lastCtrlDTime;
    bool _exitHintVisible = false;

    // Inline history cycling (fish-style prefix search)
    std::vector<std::string> _historyCandidates; ///< Cached prefix-matched history entries.
    std::optional<size_t> _historyCycleIndex;    ///< Current position in candidates (nullopt = not cycling).
    std::string _historyCycleSavedInput;         ///< Original input text before cycling started.

    /// @brief Resets inline history cycling state.
    void resetHistoryCycling();

    // Completion error buffering
    std::vector<std::string> _pendingCompletionErrors; ///< Errors from last completion for TUI display.

    // Aurora sixel fade cache
    std::string _auroraFadeSixelCache;              ///< Pre-encoded sixel string.
    int _auroraFadeCacheWidth = 0;                  ///< Content width (cols) for which cache is valid.
    int _auroraFadeCacheCellW = 0;                  ///< Cell pixel width for which cache is valid.
    int _auroraFadeCacheCellH = 0;                  ///< Cell pixel height for which cache is valid.
    core::tui::RgbColor _auroraFadeCacheBgColor {}; ///< Background color for which cache is valid.

    /// @brief Generates a pre-encoded sixel string for the aurora fade effect.
    /// @param cellPixelWidth Pixel width per cell.
    /// @param cellPixelHeight Pixel height per cell.
    /// @param contentWidthCols Content width in columns (excluding margins).
    /// @return Pre-encoded sixel string, or empty on failure.
    [[nodiscard]] std::string generateAuroraFadeSixel(int cellPixelWidth,
                                                      int cellPixelHeight,
                                                      int contentWidthCols,
                                                      core::tui::RgbColor bgColor) const;

    AgentKey _agentKey = AgentKey::None; ///< See setAgentKey().
};

} // namespace endo
