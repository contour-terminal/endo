// SPDX-License-Identifier: Apache-2.0
#include "Prompt.hpp"

#include <core/tui/Screen.hpp>
#include <core/tui/Theme.hpp>
#include <core/tui/Unicode.hpp>

#include "PromptPresets.hpp"
#include "modules/GitModule.hpp"

#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wold-style-cast"
#endif
#include <libunicode/utf8_grapheme_segmenter.h>
#if defined(__clang__)
    #pragma clang diagnostic pop
#endif

#include <shell/util/CommandResolver.hpp>

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>

#include <algorithm>
#include <ranges>
#include <span>
#include <utility>
#include <variant>

#include "PromptComponent.hpp"

namespace endo
{

Prompt::Prompt(LineLanguage& language):
    _language { language }, _promptConfig { promptPreset("endo-signature") }
{
    _promptStr = _promptConfig.indicator;
}

Prompt::~Prompt()
{
    // Screen must be destroyed before terminal shutdown
    _screen.reset();
    _promptComponent.reset();

    if (_initialized)
        _terminal.shutdown();
}

void Prompt::ensureInitialized()
{
    initialize();
}

bool Prompt::ready() const
{
    return !_aborted;
}

void Prompt::initialize()
{
    if (_initialized)
        return;

    if (auto result = _terminal.initialize(); !result)
    {
        // Fall back to non-TUI mode if terminal initialization fails
        _aborted = true;
        return;
    }

    // Ensure any protocol enable sequences are flushed
    _terminal.output().flush();

    // Create CommandResolver for tooltip support. It shares the environment and the filesystem the
    // Shell injected via setEnvironmentProvider() and setFileSystem(); fall back to the native ones
    // if none was set.
    auto const& fs = _historyFs ? *_historyFs : core::platform::NativeFileSystem::instance();
    if (!_envProvider && !_nativeEnvProvider)
        _nativeEnvProvider = core::platform::nativeProcessEnvironment();
    auto const& env = _envProvider ? *_envProvider : *_nativeEnvProvider;
    _commandResolver = std::make_unique<CommandResolver>(env, fs, _language.builtinCommandNames());

    // Create PromptComponent
    _promptComponent = std::make_unique<PromptComponent>(_language);
    _promptComponent->setPromptConfig(_promptConfig);
    _promptComponent->setPrompt(_promptStr);
    _promptComponent->setMultiline(_multilineEnabled);
    if (_pendingDynamicFieldResolver)
        _promptComponent->setDynamicFieldResolver(std::move(_pendingDynamicFieldResolver));
    if (_pendingZoneSequences)
        _promptComponent->setZoneSequences(std::move(_pendingZoneSequences));
    _promptComponent->setHistory(_history);
    _promptComponent->setCommandResolver(_commandResolver.get());

    // Set up clipboard callback to use OSC 52
    _promptComponent->setClipboardCallback([this](std::string_view text) {
        _terminal.output().copyToClipboard(text);
        _terminal.output().flush();
    });

    // Propagate terminal focus state to prompt component for visual dimming
    _terminal.onFocusChanged([this](bool focused) { _promptComponent->setTerminalFocused(focused); });

    // Create Screen with Inline viewport mode
    auto screenConfig = core::tui::ScreenConfig {
        .viewport = core::tui::Viewport::Inline,
        .fixedArea = {},
        .inlineMaxHeight = _terminal.rows() / 2, // Max 50% of terminal height
        .reflow = core::tui::DiffReflow::Inhibit,
    };
    _screen = std::make_unique<core::tui::Screen>(_terminal, screenConfig);

    // Add PromptComponent to the screen's root
    // Set initial area to full width, 1 row (will grow as needed)
    _promptComponent->setArea(core::tui::Rect { .x = 0, .y = 0, .width = _terminal.columns(), .height = 1 });
    _screen->root().addChild(*_promptComponent);

    // Set initial focus
    _screen->setFocus(_promptComponent.get());

    _initialized = true;
}

core::async::Task<std::string> Prompt::read(core::tui::runtime::TuiRuntime* runtime)
{
    initialize();
    if (_aborted)
        co_return {};

    // Clear and prepare for new input
    _promptComponent->clear();
    _promptComponent->setPrompt(_promptStr);
    _promptComponent->setMultiline(_multilineEnabled);
    // Resizes the component area to fit the current content.
    auto const resizeToContent = [this] {
        auto const pSize = _promptComponent->preferredSize();
        _promptComponent->setArea(
            core::tui::Rect { .x = 0, .y = 0, .width = _terminal.columns(), .height = pSize.height });
    };
    resizeToContent();

    // Writes lines where the prompt stands, and draws it again below them.
    auto const showAbove = [&](std::vector<std::string> const& lines) {
        auto& out = _terminal.output();
        // Hide prompt: clear inline viewport
        _screen->clearAndRelease();
        for (auto const& line: lines)
        {
            out.writeRaw(line);
            out.carriageReturn();
            out.linefeed();
        }
        out.flush();
        // Update saved cursor to AFTER the lines so flushInline()'s restoreCursor() lands here
        out.saveCursor();
        // Re-render prompt below the lines. Like Ctrl+L, this draws the prompt anew at a
        // new location, so it opens with the prompt-start zone again.
        _promptComponent->beginNewPrompt();
        _promptComponent->flushDeferredUpdates();
        resizeToContent();
        _screen->draw();
    };

    // Render initial state (skip if display() already drew current state)
    if (!_displayDrewCurrentState)
        _screen->draw();
    _displayDrewCurrentState = false;

    auto isDropping = std::exchange(_dropsTypedAhead, false);
    auto hasDropped = false;

    // Event loop — driven by the coroutine runtime instead of terminal.poll().
    while (ready())
    {
        if (isDropping && !runtime->hasBufferedInput())
        {
            isDropping = false;
            if (hasDropped)
                showAbove({ "endo: the line above was refused, so what was typed behind it does not run" });
        }

        // When unfocused, use a long poll timeout and skip deferred updates
        auto const wasFocused = _terminal.isFocused();

        // Combine hover, module auto-refresh, diagnostics debounce, and ghost text debounce timeouts
        auto timeout = -1;
        if (wasFocused)
        {
            auto const hoverTimeout = _screen->pollTimeoutMs();
            auto const moduleTimeout = _promptComponent->moduleRefreshTimeoutMs();
            auto const diagTimeout = _promptComponent->diagnosticsTimeoutMs();
            auto const ghostTimeout = _promptComponent->ghostTextTimeoutMs();
            auto const exitHintTimeout = _promptComponent->exitHintTimeoutMs();
            for (auto const t: { hoverTimeout, moduleTimeout, diagTimeout, ghostTimeout, exitHintTimeout })
            {
                if (t >= 0)
                    timeout = (timeout < 0) ? t : std::min(timeout, t);
            }
        }
        else
        {
            timeout = 5000; // Idle when unfocused — just wait for events
        }

        // Await the next event (one at a time). An indefinite wait still has to
        // resume on non-input activity (focus change, a finished background job),
        // which arrives as a std::nullopt wake; nextEvent() cannot represent "no
        // event", so use nextEventFor with a long sentinel for the blocking case.
        auto const waitFor =
            (timeout < 0) ? _longestWait : std::min(_longestWait, std::chrono::milliseconds { timeout });
        auto event = std::optional<core::tui::InputEvent> {};
        try
        {
            event = co_await runtime->nextEventFor(waitFor);
        }
        catch (core::async::OperationCancelled const&)
        {
            // The terminal's input has ended (it hung up, or its handle closed): no read will
            // ever return anything again, so the prompt is done, exactly as after Ctrl+D. Treating
            // it as "try again" would re-enter this wait at once, forever, at full CPU.
            if (runtime->inputClosed())
            {
                _aborted = true;
                _terminalGone = true;
                _lastAction = PromptComponent::Action::Eof;
            }
            // Otherwise SIGINT/cancellation while waiting: abandon this read.
            co_return {};
        }

        // Re-read focus state after the wait — a FocusEvent may have been consumed.
        auto const nowFocused = _terminal.isFocused();
        auto const focusChanged = (wasFocused != nowFocused);

        // No event (timeout or non-input activity): run idle work (e.g. report
        // finished jobs) and idle ticks (focus dimming / hover), then keep waiting.
        // The partially-typed line is preserved — this path never co_returns.
        if (!event)
        {
            if (_onIdle)
                _onIdle();
            if (_hasHungUp && _hasHungUp())
            {
                _aborted = true;
                _terminalGone = true;
                _lastAction = PromptComponent::Action::Eof;
                co_return {};
            }
            if (_newsSource)
                if (auto const news = _newsSource(); !news.empty())
                {
                    showAbove(news);
                    continue;
                }
            if (focusChanged)
            {
                _promptComponent->flushDeferredUpdates();
                resizeToContent();
                _screen->draw();
            }
            else if (nowFocused)
            {
                // Only if something shown has changed: a prompt that waits writes nothing.
                auto const hadTooltip = _screen->isTooltipVisible();
                _screen->tickHover();
                auto const changed = _promptComponent->updateWhileWaiting();
                if (changed || hadTooltip != _screen->isTooltipVisible())
                {
                    resizeToContent();
                    _screen->draw();
                }
            }
            continue;
        }

        auto needsRedraw = false;
        auto const& ev = *event;

        if (isDropping)
        {
            auto const* const key = std::get_if<core::tui::KeyEvent>(&ev);
            if (key != nullptr || std::holds_alternative<core::tui::PasteEvent>(ev))
            {
                // Nobody misses an Enter alone.
                hasDropped = hasDropped || key == nullptr || key->key != core::tui::KeyCode::Enter;
                continue;
            }
        }

        // Handle resize events
        if (std::holds_alternative<core::tui::ResizeEvent>(ev))
        {
            onResize();
            needsRedraw = true;
        }
        // Skip modifier-only key events (Ctrl, Alt, Shift, CapsLock, etc. pressed alone).
        else if (auto const* key = std::get_if<core::tui::KeyEvent>(&ev);
                 key && core::tui::isModifierOnlyKey(key->key))
        {
            // No-op: produces no text or editing action.
        }
        else
        {
            // Dispatch through Screen (hover, tooltip hide, mouse → click-to-cursor)
            auto const screenResult = _screen->dispatchEvent(ev);
            if (screenResult == core::tui::EventResult::Handled
                && std::holds_alternative<core::tui::MouseEvent>(ev))
                needsRedraw = true;

            switch (_promptComponent->processInput(ev))
            {
                case PromptComponent::Action::Submit: {
                    // Redraw to clear ghost text before moving cursor
                    _screen->draw();
                    auto& out = _terminal.output();
                    auto const inputText = std::string(_promptComponent->text());
                    if (_promptConfig.transient != TransientMode::Off)
                    {
                        emitTransientPrompt(inputText);
                    }
                    else
                    {
                        // Move cursor past the editor region (including bottom padding)
                        auto const totalLines = _promptComponent->inputField().lineCount();
                        auto const cursorLine = _promptComponent->inputField().cursorLine();
                        auto const linesToMoveDown =
                            totalLines - cursorLine - 1 + _promptComponent->bottomPadding();
                        if (linesToMoveDown > 0)
                            out.moveDown(linesToMoveDown);
                    }
                    out.carriageReturn();
                    out.linefeed();
                    out.enableReflow();
                    out.flush();
                    _lastAction = PromptComponent::Action::Submit;
                    co_return inputText;
                }
                case PromptComponent::Action::NewPrompt: {
                    // Abandon current input and start a fresh prompt
                    _screen->draw();
                    auto& out = _terminal.output();
                    auto const inputText = std::string(_promptComponent->text());
                    if (_promptConfig.transient != TransientMode::Off)
                    {
                        emitTransientPrompt(inputText);
                    }
                    else
                    {
                        auto const totalLines = _promptComponent->inputField().lineCount();
                        auto const cursorLine = _promptComponent->inputField().cursorLine();
                        auto const linesToMoveDown =
                            totalLines - cursorLine - 1 + _promptComponent->bottomPadding();
                        if (linesToMoveDown > 0)
                            out.moveDown(linesToMoveDown);
                    }
                    out.carriageReturn();
                    out.linefeed();
                    out.enableReflow();
                    out.flush();
                    _lastAction = PromptComponent::Action::NewPrompt;
                    co_return {};
                }
                case PromptComponent::Action::Abort:
                    // Ctrl+C - clear line and return empty
                    _terminal.output().writeText("^C", {});
                    _terminal.output().carriageReturn();
                    _terminal.output().linefeed();
                    _terminal.output().enableReflow();
                    _terminal.output().flush();
                    _promptComponent->clear();
                    _lastAction = PromptComponent::Action::Abort;
                    co_return {};
                case PromptComponent::Action::Eof:
                    // Ctrl+D on empty line - signal EOF
                    _terminal.output().carriageReturn();
                    _terminal.output().linefeed();
                    _terminal.output().enableReflow();
                    _terminal.output().flush();
                    _aborted = true;
                    _lastAction = PromptComponent::Action::Eof;
                    co_return {};
                case PromptComponent::Action::AgentMode: {
                    _promptComponent->clear();
                    _screen->clearAndRelease();
                    _lastAction = PromptComponent::Action::AgentMode;
                    co_return {};
                }
                case PromptComponent::Action::CommandPalette: needsRedraw = true; break;
                case PromptComponent::Action::Changed: needsRedraw = true; break;
                case PromptComponent::Action::ClearScreen: {
                    // Clear screen and move prompt to top
                    auto& out = _terminal.output();
                    out.clearScreen();
                    out.flush();
                    // Reset cursor tracking since screen was cleared and cursor moved to top
                    _screen->releaseCursor();
                    // The redrawn prompt is a new prompt for the terminal's semantic zones.
                    _promptComponent->beginNewPrompt();
                    needsRedraw = true;
                    break;
                }
                case PromptComponent::Action::None: break;
            }
        }

        // Display completion errors above the prompt if any
        if (_promptComponent->hasPendingCompletionErrors())
        {
            auto errors = _promptComponent->takePendingCompletionErrors();
            showAbove(errors);
            continue; // skip the normal needsRedraw path
        }

        if (needsRedraw)
        {
            _promptComponent->flushDeferredUpdates();
            resizeToContent();
            _screen->draw();
        }
    }

    co_return {};
}

void Prompt::setOnIdle(std::function<void()> callback)
{
    _onIdle = std::move(callback);
}

void Prompt::setNewsSource(std::function<std::vector<std::string>()> source)
{
    _newsSource = std::move(source);
}

void Prompt::setPrompt(std::string_view promptStr)
{
    _promptStr = std::string(promptStr);
    if (_promptComponent)
        _promptComponent->setPrompt(_promptStr);
}

void Prompt::addHistory(std::string entry)
{
    if (_promptComponent)
        _promptComponent->addHistory(std::move(entry));
}

void Prompt::onResize()
{
    _terminal.output().updateDimensions();
    if (_screen)
        _screen->invalidate();
}

void Prompt::display()
{
    initialize();
    if (_aborted)
        return;

    // Prepare the input
    _promptComponent->clear();
    _promptComponent->setPrompt(_promptStr);
    _promptComponent->setMultiline(_multilineEnabled);

    // Update component area
    auto prefSize = _promptComponent->preferredSize();
    _promptComponent->setArea(
        core::tui::Rect { .x = 0, .y = 0, .width = _terminal.columns(), .height = prefSize.height });

    // Render; this is a new prompt, so its first row opens with the prompt-start zone.
    _promptComponent->beginNewPrompt();
    _screen->draw();
    _displayDrewCurrentState = true;
}

void Prompt::suspend()
{
    if (_initialized)
        _terminal.suspend();
}

void Prompt::resume()
{
    if (_initialized)
    {
        _terminal.resume();
        _terminal.output().updateDimensions(); // Refresh cached dimensions after child exit

        // Check if the command left the cursor at a non-column-1 position,
        // indicating output that didn't end with a newline. Show a dim indicator
        // (like fish shell) and move to a fresh line.
        if (auto const cursor = _terminal.queryCursorPosition(); cursor && cursor->second > 1)
            emitPartialLineIndicator(core::platform::standardOutput(), cursor->second);

        if (_screen)
        {
            // Release cursor tracking since external output (shell commands) may have
            // moved the cursor to an unknown position.
            _screen->releaseCursor();
        }
    }
}

void Prompt::setTheme(core::tui::Theme theme)
{
    if (_screen)
        _screen->setTheme(theme);
    if (_promptComponent)
        _promptComponent->markStale();
}

void Prompt::setPromptConfig(PromptConfig config)
{
    _promptConfig = std::move(config);
    // Update the prompt indicator string to match config
    _promptStr = _promptConfig.indicator;
    if (_promptComponent)
    {
        _promptComponent->setPromptConfig(_promptConfig);
        _promptComponent->setPrompt(_promptStr);
    }
}

PromptConfig const& Prompt::promptConfig() const noexcept
{
    return _promptConfig;
}

void Prompt::setPromptContext(PromptContext context)
{
    if (_promptComponent)
        _promptComponent->setPromptContext(std::move(context));
}

void Prompt::setDynamicFieldResolver(PromptComponent::DynamicFieldResolver resolver)
{
    // The Shell installs its resolver from its constructor, which runs before the
    // terminal-dependent `initialize()` has created `_promptComponent`. Cache the
    // resolver so it can be forwarded to the component the moment it's built.
    if (_promptComponent)
        _promptComponent->setDynamicFieldResolver(std::move(resolver));
    else
        _pendingDynamicFieldResolver = std::move(resolver);
}

void Prompt::setZoneSequences(PromptZoneSequenceFn fn)
{
    // Installed from the Shell constructor, before initialize() creates _promptComponent.
    if (_promptComponent)
        _promptComponent->setZoneSequences(std::move(fn));
    else
        _pendingZoneSequences = std::move(fn);
}

GitModule const* Prompt::gitModule() const noexcept
{
    return _promptComponent ? _promptComponent->gitModule() : nullptr;
}

void Prompt::languageChanged()
{
    if (_promptComponent)
        _promptComponent->languageChanged();
}

void Prompt::setHistory(History const* history)
{
    _history = history;
    if (_promptComponent)
        _promptComponent->setHistory(history);
}

void Prompt::setEnvironmentProvider(core::platform::ProcessEnvironment const* env)
{
    _envProvider = env;
    if (_promptComponent)
        _promptComponent->setEnvironmentProvider(env);
}

void Prompt::setWorkingDirectory(core::platform::WorkingDirectory const* workingDirectory)
{
    _workingDirectory = workingDirectory;
    if (_promptComponent)
        _promptComponent->setWorkingDirectory(workingDirectory);
}

void Prompt::setFileSystem(core::platform::FileSystem const* fs)
{
    _historyFs = fs;
    if (_promptComponent)
        _promptComponent->setFileSystem(fs);
}

void Prompt::setCommandRegistry(core::tui::CommandRegistry* registry)
{
    if (_promptComponent)
        _promptComponent->setCommandRegistry(registry);
}

void Prompt::setMultilineEnabled(bool enable)
{
    _multilineEnabled = enable;
    if (_promptComponent)
        _promptComponent->setMultiline(enable);
}

bool Prompt::isMultilineEnabled() const noexcept
{
    return _multilineEnabled;
}

void Prompt::bindKey(core::tui::KeyChord chord, core::tui::EditAction action)
{
    initialize();
    if (_promptComponent)
        _promptComponent->inputField().keyBindings().bind(chord, action);
}

void Prompt::unbindKey(core::tui::KeyChord chord)
{
    initialize();
    if (_promptComponent)
        _promptComponent->inputField().keyBindings().unbind(chord);
}

void Prompt::resetKeyBindings()
{
    initialize();
    if (_promptComponent)
        _promptComponent->inputField().setKeyBindings(core::tui::KeyBindings::defaults());
}

void Prompt::setKeyBindings(core::tui::KeyBindings bindings)
{
    initialize();
    if (_promptComponent)
        _promptComponent->inputField().setKeyBindings(std::move(bindings));
}

core::tui::KeyBindings const& Prompt::keyBindings() const
{
    // Without a terminal, or before the first prompt, there is no component.
    static auto const defaultBindings = core::tui::KeyBindings::defaults();
    if (_promptComponent)
        return _promptComponent->inputField().keyBindings();
    return defaultBindings;
}

/// @brief Writes a line of the input in its colours.
/// @param out The terminal output to write to.
/// @param text The line.
/// @param colours One for each of its grapheme clusters; where they end, the default colour counts.
/// @return How many grapheme clusters the line has.
static std::size_t writeColoured(core::tui::TerminalOutput& out,
                                 std::string_view text,
                                 std::span<core::tui::HighlightCategory const> colours)
{
    auto const colourAt = [&](std::size_t index) {
        return index < colours.size() ? colours[index] : core::tui::HighlightCategory::Default;
    };
    auto const write = [&](std::string_view part, core::tui::HighlightCategory category) {
        out.writeText(
            part,
            core::tui::Style { .fg = core::tui::categoryColorFromIndex(
                                   static_cast<int>(category), core::tui::currentTheme().syntaxColors) });
    };

    // Clusters of the same colour that follow each other are written together.
    auto index = std::size_t { 0 };
    auto start = std::size_t { 0 };
    auto colour = colourAt(0);
    auto segmenter = unicode::utf8_grapheme_segmenter(text);
    for (auto each = segmenter.begin(); each != segmenter.end(); ++each, ++index)
    {
        if (colourAt(index) == colour)
            continue;
        auto const at = static_cast<std::size_t>(each._clusterStart - text.data());
        write(text.substr(start, at - start), colour);
        start = at;
        colour = colourAt(index);
    }
    if (start < text.size())
        write(text.substr(start), colour);
    return index;
}

namespace detail
{

    void collapseForTransient(core::tui::TerminalOutput& out, TransientGeometry const& geometry)
    {
        auto const currentRow = geometry.topPad + geometry.aurora + geometry.chrome + geometry.cursorLine;

        // Move cursor up to the top of the prompt region
        if (currentRow > 0)
            out.moveUp(currentRow);

        // Clear top padding rows to preserve vertical spacing
        for ([[maybe_unused]] auto const row: std::views::iota(0, geometry.topPad))
        {
            out.carriageReturn();
            out.clearLine();
            out.moveDown(1);
        }

        out.carriageReturn();

        // Delete the aurora row so the A-marked line below it moves up into row topPad.
        if (geometry.aurora > 0)
            out.deleteLines(geometry.aurora);
    }

    int writeTransientLines(core::tui::TerminalOutput& out,
                            TransientMode mode,
                            std::string_view inputText,
                            std::span<core::tui::HighlightCategory const> colours,
                            int columns)
    {
        // The first row holds the prompt mark: write onto it, never erase it whole (see the header).
        constexpr auto Arrow = std::string_view { "\u276F " };
        auto prefixWidth = 0;
        if (mode == TransientMode::Arrow)
        {
            out.writeText(Arrow, core::tui::Style { .dim = true });
            prefixWidth = core::tui::stringWidth(Arrow);
        }
        else if (inputText.empty() || inputText.front() == '\n')
        {
            out.writeText(" ", core::tui::Style {});
            prefixWidth = 1;
        }

        // A first row that fills the terminal leaves the cursor pending a wrap on its last cell,
        // where a clear-to-end-of-line would erase that cell; there is nothing left to clear.
        auto const clearRestOfFirstRow = [&](std::string_view firstLine) {
            if (prefixWidth + core::tui::stringWidth(firstLine) < columns)
                out.clearToEndOfLine();
        };

        // Show full command input, each line on its own terminal row
        auto linesWritten = 0;
        auto remaining = inputText;
        while (!remaining.empty())
        {
            auto const newlinePos = remaining.find('\n');
            auto const line = remaining.substr(0, newlinePos);
            if (linesWritten > 0)
            {
                out.moveDown(1);
                out.carriageReturn();
                out.clearLine();
            }
            // The line break is a cluster too.
            auto const written = writeColoured(out, line, colours) + 1;
            colours = colours.subspan(std::min(written, colours.size()));
            if (linesWritten == 0)
                clearRestOfFirstRow(line);
            ++linesWritten;
            if (newlinePos == std::string_view::npos)
                break;
            remaining = remaining.substr(newlinePos + 1);
        }

        if (linesWritten == 0)
            clearRestOfFirstRow({});
        return linesWritten;
    }

    void clearBelowTransient(core::tui::TerminalOutput& out,
                             TransientGeometry const& geometry,
                             int linesWritten)
    {
        // The aurora row is deleted by the collapse, so the region is that much shorter afterwards.
        auto const totalHeight = geometry.topPad + geometry.chrome + geometry.inputLines + geometry.botPad;
        // Empty input still occupies the first row, which holds the written space.
        auto const contentRows = std::max(linesWritten, 1);

        // Clear remaining rows (including padding rows with NBSP markers)
        for ([[maybe_unused]] auto const row: std::views::iota(geometry.topPad + contentRows, totalHeight))
        {
            out.moveDown(1);
            out.carriageReturn();
            out.clearLine();
        }

        // Cursor is now at row (totalHeight - 1). Reposition so that the subsequent
        // \r\n in the submit handler preserves exactly the configured spacing.
        if (auto const excessRows = totalHeight - geometry.topPad - contentRows - geometry.botPad;
            excessRows > 0)
            out.moveUp(excessRows);
    }

} // namespace detail

void Prompt::emitTransientPrompt(std::string_view inputText)
{
    if (_promptConfig.transient == TransientMode::Off)
        return;

    auto& out = _terminal.output();
    auto const geometry = detail::TransientGeometry {
        .topPad = _promptComponent->topPadding(),
        .aurora = _promptComponent->auroraFadeHeight(),
        .chrome = _promptComponent->chromeHeight(),
        .inputLines = _promptComponent->inputField().lineCount(),
        .cursorLine = _promptComponent->inputField().cursorLine(),
        .botPad = _promptComponent->bottomPadding(),
    };

    detail::collapseForTransient(out, geometry);

    // Write transient content at row topPad (after the padding)
    auto const linesWritten = detail::writeTransientLines(
        out, _promptConfig.transient, inputText, _language.coloursOf(inputText), _terminal.columns());

    detail::clearBelowTransient(out, geometry, linesWritten);
}

void emitPartialLineIndicator(core::platform::NativeHandle handle, int cursorColumn)
{
    if (cursorColumn <= 1)
        return;

    // SGR 2 (dim) + U+23CE (return symbol) + SGR 0 (reset) + CSI K (clear to EOL) + CR LF
    static constexpr std::string_view Indicator = "\033[2m\u23CE\033[0m\033[K\r\n";
    core::platform::platformWrite(handle, Indicator.data(), Indicator.size());
}

} // namespace endo
