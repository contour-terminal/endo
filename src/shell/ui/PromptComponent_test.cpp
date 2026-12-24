// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegrationSequences.hpp>
#include <shell/completion/Completer.hpp>
#include <shell/completion/CoreVmCompletion.hpp>
#include <shell/ui/PromptPresets.hpp>

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/PathUtils.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/testing/ScopedTempDir.hpp>
#include <core/tui/Buffer.hpp>
#include <core/tui/Canvas.hpp>
#include <core/tui/InputEvent.hpp>
#include <core/tui/Theme.hpp>
#include <core/tui/Tooltip.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include "CoreVmLineLanguage.hpp"
#include "LineLanguage.hpp"
#include "PromptComponent.hpp"

using namespace endo;

namespace
{

/// @brief Creates a Ctrl+D key event (EOF on empty input).
core::tui::InputEvent ctrlD()
{
    return core::tui::KeyEvent { .key = static_cast<core::tui::KeyCode>('d'),
                                 .modifiers = core::tui::Modifier::Ctrl,
                                 .codepoint = 'd' };
}

/// @brief Creates a Ctrl+C key event.
core::tui::InputEvent ctrlC()
{
    return core::tui::KeyEvent { .key = static_cast<core::tui::KeyCode>('c'),
                                 .modifiers = core::tui::Modifier::Ctrl,
                                 .codepoint = 'c' };
}

/// @brief Creates a regular character key event.
core::tui::InputEvent charEvent(char ch)
{
    return core::tui::KeyEvent { .key = static_cast<core::tui::KeyCode>(ch),
                                 .modifiers = core::tui::Modifier::None,
                                 .codepoint = static_cast<char32_t>(ch) };
}

/// @brief Creates a Backspace key event.
core::tui::InputEvent backspaceEvent()
{
    return core::tui::KeyEvent { .key = core::tui::KeyCode::Backspace,
                                 .modifiers = core::tui::Modifier::None };
}

/// @brief Creates a Tab key event (triggers completion).
core::tui::InputEvent tabEvent()
{
    return core::tui::KeyEvent { .key = core::tui::KeyCode::Tab, .modifiers = core::tui::Modifier::None };
}

/// @brief Creates a Ctrl+E key event (accepts ghost text at end of line).
core::tui::InputEvent ctrlE()
{
    return core::tui::KeyEvent { .key = static_cast<core::tui::KeyCode>('e'),
                                 .modifiers = core::tui::Modifier::Ctrl,
                                 .codepoint = 'e' };
}

/// @brief Creates a Ctrl+W key event (word-backward delete / DeleteWordBackward).
core::tui::InputEvent ctrlW()
{
    return core::tui::KeyEvent { .key = static_cast<core::tui::KeyCode>('w'),
                                 .modifiers = core::tui::Modifier::Ctrl,
                                 .codepoint = 'w' };
}

/// @brief Builds a prefix-consistent suggest function: completes any prefix of @p completion to it.
///
/// Mirrors a real prefix completer just enough to exercise the ghost-text lifecycle, and lets a
/// test count how often the (notionally expensive) completer is consulted.
PromptComponent::SuggestFn prefixSuggest(std::string completion, int* calls = nullptr)
{
    return [word = std::move(completion), calls](std::string_view text,
                                                 std::size_t /*cursor*/) -> std::optional<std::string> {
        if (calls)
            ++*calls;
        if (!text.empty() && word.starts_with(text) && text.size() < word.size())
            return word.substr(text.size());
        return std::nullopt;
    };
}

} // namespace

TEST_CASE("PromptComponent.ctrl_d_first_press_shows_hint", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto const action = comp.processInput(ctrlD());
    CHECK(action == PromptComponent::Action::Changed);
    CHECK(comp.inputField().hasGhostText());
}

TEST_CASE("PromptComponent.ctrl_d_double_press_exits", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto const first = comp.processInput(ctrlD());
    CHECK(first == PromptComponent::Action::Changed);

    auto const second = comp.processInput(ctrlD());
    CHECK(second == PromptComponent::Action::Eof);
}

TEST_CASE("PromptComponent.ctrl_c_gives_up_the_line", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    comp.setMultiline(true);
    // Also an empty one, and one of several lines.
    for (auto const* const text: { "", "let", "echo \"abc\ndef" })
    {
        CAPTURE(text);
        comp.inputField().setText(text);
        CHECK(comp.processInput(ctrlC()) == PromptComponent::Action::Abort);
        // It is still there to be drawn for the last time.
        CHECK(comp.text() == text);
    }

    // After the first Ctrl+D it takes back the question.
    comp.inputField().setText("");
    CHECK(comp.processInput(ctrlD()) == PromptComponent::Action::Changed);
    CHECK(comp.processInput(ctrlC()) == PromptComponent::Action::Abort);
    CHECK_FALSE(comp.inputField().hasGhostText());
    CHECK(comp.processInput(ctrlD()) == PromptComponent::Action::Changed);
}

TEST_CASE("PromptComponent.ctrl_c_copies_a_selection", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    comp.inputField().setText("let");
    std::ignore = comp.processInput(
        core::tui::KeyEvent { .key = static_cast<core::tui::KeyCode>('a'),
                              .modifiers = core::tui::Modifier::Ctrl | core::tui::Modifier::Shift,
                              .codepoint = 'a' });
    REQUIRE(comp.inputField().hasSelection());
    CHECK(comp.processInput(ctrlC()) == PromptComponent::Action::Changed);
    CHECK(comp.text() == "let");
}

TEST_CASE("PromptComponent.ctrl_c_does_what_the_user_has_bound", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    comp.inputField().setText("let");
    comp.inputField().keyBindings().bind(core::tui::KeyChord::fromChar('c', core::tui::Modifier::Ctrl),
                                         core::tui::EditAction::MoveToLineStart);
    CHECK(comp.processInput(ctrlC()) != PromptComponent::Action::Abort);
}

TEST_CASE("PromptComponent.ctrl_c_first_closes_what_is_open", "[prompt]")
{
    auto history = endo::InMemoryHistory {};
    history.add("echo one");
    history.add("echo two");
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    comp.setHistory(&history);
    comp.inputField().setText("echo");
    std::ignore = comp.processInput(core::tui::KeyEvent { .key = static_cast<core::tui::KeyCode>('r'),
                                                          .modifiers = core::tui::Modifier::Ctrl,
                                                          .codepoint = 'r' });
    REQUIRE(comp.completionVisible());
    CHECK(comp.processInput(ctrlC()) == PromptComponent::Action::Changed);
    CHECK_FALSE(comp.completionVisible());
    CHECK(comp.text() == "echo");
    CHECK(comp.processInput(ctrlC()) == PromptComponent::Action::Abort);
}

TEST_CASE("PromptComponent.tab_inserts_common_prefix_before_popup", "[prompt]")
{
    // Bash-style completion: the first Tab fills in the longest common prefix shared by
    // all candidates (e.g. "last" -> "lastrada-") without showing the popup; only the
    // next Tab opens the popup to disambiguate.
    namespace fs = std::filesystem;
    auto const baseGuard = core::testing::ScopedTempDir { "endo_prompt_common_prefix" };
    auto const& base = baseGuard.path();
    fs::create_directories(base / "lastrada-tools");
    fs::create_directories(base / "lastrada-config");

    endo::InMemoryHistory history;
    core::platform::testing::TestProcessEnvironment env;
    core::platform::testing::TestWorkingDirectory workingDirectory;
    endo::FSharpPersistentState fsharpState;
    // Real filesystem: these complete against directories created on disk above,
    // and assert the on-disk capitalisation that only a real lookup can supply.
    auto const& fileSystem = core::platform::NativeFileSystem::instance();
    auto const owned = endo::createCoreVmCompleter(env, workingDirectory, history, fsharpState, fileSystem);
    auto& completer = *owned;

    // Use an absolute path so only file-path completion applies (mirrors `cd D:/last`).
    // The inserted prefix carries the directory's real on-disk capitalization, so the
    // expectation is built from canonicalCasePath(), not the raw (possibly short-name)
    // temp path.
    auto const typed = "cd " + core::platform::normalizePath((base / "last").string());
    auto const expected = "cd " + core::platform::canonicalCasePath(base) + "/lastrada-";

    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    coreVm.setCompleter(&completer);
    comp.inputField().setText(typed);

    // First Tab: insert the longest common prefix, no popup yet.
    (void) comp.processInput(tabEvent());
    CHECK(comp.text() == expected);
    CHECK_FALSE(comp.completionVisible());

    // Second Tab: the common prefix no longer extends the word, so show the popup.
    (void) comp.processInput(tabEvent());
    CHECK(comp.completionVisible());
}

TEST_CASE("PromptComponent.tab_quotes_path_with_space", "[prompt]")
{
    // Completing a path whose value contains a space must insert it wrapped in a
    // double quote so it stays a single argument. A directory candidate leaves the
    // quote open so completion can continue inside it.
    namespace fs = std::filesystem;
    auto const baseGuard = core::testing::ScopedTempDir { "endo_prompt_quote_space" };
    auto const& base = baseGuard.path();
    fs::create_directories(base / "space dir");

    endo::InMemoryHistory history;
    core::platform::testing::TestProcessEnvironment env;
    core::platform::testing::TestWorkingDirectory workingDirectory;
    endo::FSharpPersistentState fsharpState;
    // Real filesystem: these complete against directories created on disk above,
    // and assert the on-disk capitalisation that only a real lookup can supply.
    auto const& fileSystem = core::platform::NativeFileSystem::instance();
    auto const owned = endo::createCoreVmCompleter(env, workingDirectory, history, fsharpState, fileSystem);
    auto& completer = *owned;

    auto const typed = "cd " + core::platform::normalizePath((base / "space").string());
    auto const expected = "cd \"" + core::platform::canonicalCasePath(base) + "/space dir/";

    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    coreVm.setCompleter(&completer);
    comp.inputField().setText(typed);

    (void) comp.processInput(tabEvent());
    CHECK(comp.text() == expected);
}

TEST_CASE("PromptComponent.ctrl_d_after_timeout_shows_hint_again", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    // Use a short timeout for testing
    auto config = comp.promptConfig();
    config.exitConfirmTimeoutMs = 50;
    comp.setPromptConfig(std::move(config));

    auto const first = comp.processInput(ctrlD());
    CHECK(first == PromptComponent::Action::Changed);

    // Wait for timeout to expire
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    comp.flushDeferredUpdates();

    // Next Ctrl+D should show hint again (not exit)
    auto const third = comp.processInput(ctrlD());
    CHECK(third == PromptComponent::Action::Changed);
    CHECK(comp.inputField().hasGhostText());
}

TEST_CASE("PromptComponent.typing_after_ctrl_d_clears_hint", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto const first = comp.processInput(ctrlD());
    CHECK(first == PromptComponent::Action::Changed);
    CHECK(comp.inputField().hasGhostText());

    // Type a character — this clears the hint
    auto const typed = comp.processInput(charEvent('a'));
    CHECK(typed == PromptComponent::Action::Changed);
    // Ghost text should be cleared (the exit hint was dismissed)
    CHECK_FALSE(comp.inputField().hasGhostText());
}

// ============================================================================
// Ghost-text first-deletion flicker (typing the last suggestion char, then backspace)
// ============================================================================

TEST_CASE("PromptComponent.ghost_text_no_flicker_on_first_backspace", "[prompt]")
{
    // Reproduces the first-deletion flicker: a stable ghost is showing; the user types the final
    // char of the suggestion (trimming the ghost to empty) and immediately backspaces, BEFORE the
    // 100ms ghost-text debounce fires. Without the consumed-prefix restore, the ghost would be
    // blank for that frame and only reappear after the debounce — a visible flash.
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    comp.setSuggestFn(prefixSuggest("git checkout"));

    for (char const ch: std::string_view("git checkou"))
        (void) comp.processInput(charEvent(ch));
    std::this_thread::sleep_for(std::chrono::milliseconds(110)); // let the ghost debounce elapse
    comp.flushDeferredUpdates();                                 // settle: ghost is "t" and stable
    REQUIRE(comp.inputField().text() == "git checkou");
    REQUIRE(comp.inputField().ghostText() == "t");

    // Type the final 't' — trims the ghost to empty (suggestion fully consumed).
    (void) comp.processInput(charEvent('t'));
    CHECK(comp.inputField().text() == "git checkout");
    CHECK(comp.inputField().ghostText().empty());

    // Immediate backspace, no debounce flush in between: the ghost must already be correct.
    (void) comp.processInput(backspaceEvent());
    CHECK(comp.inputField().text() == "git checkou");
    CHECK(comp.inputField().ghostText() == "t"); // restored synchronously — no flash
}

TEST_CASE("PromptComponent.ghost_text_first_backspace_survives_debounce_recompute", "[prompt]")
{
    // The synchronously restored ghost must agree with what the debounced recompute produces, so the
    // later flush is a no-op rather than a second visible change.
    int calls = 0;
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    comp.setSuggestFn(prefixSuggest("git checkout", &calls));

    for (char const ch: std::string_view("git checkou"))
        (void) comp.processInput(charEvent(ch));
    std::this_thread::sleep_for(std::chrono::milliseconds(110));
    comp.flushDeferredUpdates();
    (void) comp.processInput(charEvent('t'));
    (void) comp.processInput(backspaceEvent());
    REQUIRE(comp.inputField().ghostText() == "t");

    // Let the debounce fire: recompute for "git checkou" yields the same "t" — ghost unchanged.
    std::this_thread::sleep_for(std::chrono::milliseconds(110));
    comp.flushDeferredUpdates();
    CHECK(comp.inputField().ghostText() == "t");
}

TEST_CASE("PromptComponent.ghost_restored_after_accept_then_word_backspace", "[prompt]")
{
    // The user-reported flicker: accept the whole ghost (Ctrl+E), then word-backward delete
    // (Ctrl+W) the last word. The word must reappear as ghost synchronously (no flush between),
    // and the later debounce flush must not change it.
    int calls = 0;
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    comp.setSuggestFn(prefixSuggest("cmake --build install", &calls));

    for (char const ch: std::string_view("cmake"))
        (void) comp.processInput(charEvent(ch));
    std::this_thread::sleep_for(std::chrono::milliseconds(110));
    comp.flushDeferredUpdates();
    REQUIRE(comp.inputField().ghostText() == " --build install");

    // Accept the whole suggestion.
    (void) comp.processInput(ctrlE());
    REQUIRE(comp.inputField().text() == "cmake --build install");
    REQUIRE(comp.inputField().ghostText().empty());

    // Word-backward delete with NO flush in between: the ghost must already be correct.
    auto const callsBeforeDelete = calls;
    (void) comp.processInput(ctrlW());
    CHECK(comp.inputField().text() == "cmake --build ");
    CHECK(comp.inputField().ghostText() == "install"); // restored synchronously — no flash
    CHECK(calls == callsBeforeDelete);                 // no blocking completer call on the delete

    // Debounce fires later: recompute yields the same "install" — ghost unchanged.
    std::this_thread::sleep_for(std::chrono::milliseconds(110));
    comp.flushDeferredUpdates();
    CHECK(comp.inputField().ghostText() == "install");
}

TEST_CASE("PromptComponent.ghost_restored_after_accept_then_char_backspace", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    comp.setSuggestFn(prefixSuggest("cmake build"));

    for (char const ch: std::string_view("cmake"))
        (void) comp.processInput(charEvent(ch));
    std::this_thread::sleep_for(std::chrono::milliseconds(110));
    comp.flushDeferredUpdates();
    REQUIRE(comp.inputField().ghostText() == " build");

    (void) comp.processInput(ctrlE());
    REQUIRE(comp.inputField().text() == "cmake build");

    (void) comp.processInput(backspaceEvent());
    CHECK(comp.inputField().text() == "cmake buil");
    CHECK(comp.inputField().ghostText() == "d"); // last accepted char restored synchronously
}

TEST_CASE("PromptComponent.accept_suppresses_pending_recompute", "[prompt]")
{
    // A prior keystroke leaves the ghost-text debounce armed with an aged timestamp. Accepting must
    // suppress that pending recompute — otherwise the recompute for the now-complete text yields
    // nothing and clears the consumed-prefix seed, so the following word-delete would flicker.
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    comp.setSuggestFn(prefixSuggest("cmake --build install"));

    // Settle a visible ghost first (so Ctrl+E's accept guard sees it).
    for (char const ch: std::string_view("cmake"))
        (void) comp.processInput(charEvent(ch));
    std::this_thread::sleep_for(std::chrono::milliseconds(110));
    comp.flushDeferredUpdates();
    REQUIRE(comp.inputField().ghostText() == " --build install");

    // Type a matching char: ghost stays visible (trim) but the debounce is re-armed. Age it past
    // the window WITHOUT flushing — the dirty flag is now stale-armed while the ghost still shows.
    (void) comp.processInput(charEvent(' '));
    REQUIRE(comp.inputField().ghostText() == "--build install");
    std::this_thread::sleep_for(std::chrono::milliseconds(110));

    // Accept; my fix clears the pending recompute so the seed survives the next flush.
    (void) comp.processInput(ctrlE());
    REQUIRE(comp.inputField().text() == "cmake --build install");
    comp.flushDeferredUpdates(); // must be a no-op for the ghost state (seed preserved)

    (void) comp.processInput(ctrlW());
    CHECK(comp.inputField().text() == "cmake --build ");
    CHECK(comp.inputField().ghostText() == "install"); // seed survived → synchronous restore
}

TEST_CASE("PromptComponent.non_tail_edit_after_accept_does_not_resurrect_wrong_ghost", "[prompt]")
{
    // After accept, deleting a char that is NOT a tail of the accepted suffix must not invent a
    // wrong ghost (the InputField guards on wasAtEnd / ends_with).
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    comp.setSuggestFn(prefixSuggest("cmake build"));

    for (char const ch: std::string_view("cmake"))
        (void) comp.processInput(charEvent(ch));
    std::this_thread::sleep_for(std::chrono::milliseconds(110));
    comp.flushDeferredUpdates();
    (void) comp.processInput(ctrlE());
    REQUIRE(comp.inputField().text() == "cmake build");

    // Move cursor one left (now between 'l' and 'd'), then backspace deletes the 'l' — a mid-buffer
    // edit, not at end → no synchronous restore.
    (void) comp.processInput(
        core::tui::InputEvent { core::tui::KeyEvent { .key = core::tui::KeyCode::Left } });
    (void) comp.processInput(backspaceEvent());
    CHECK(comp.inputField().text() == "cmake buid");
    CHECK(comp.inputField().ghostText().empty()); // no wrong ghost invented
}

TEST_CASE("PromptComponent.ctrl_d_immediate_exit_when_disabled", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto config = comp.promptConfig();
    config.exitConfirmTimeoutMs = 0;
    comp.setPromptConfig(std::move(config));

    auto const action = comp.processInput(ctrlD());
    CHECK(action == PromptComponent::Action::Eof);
}

TEST_CASE("PromptComponent.exitHintTimeoutMs_no_hint", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    CHECK(comp.exitHintTimeoutMs() == -1);
}

TEST_CASE("PromptComponent.exitHintTimeoutMs_with_active_hint", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    (void) comp.processInput(ctrlD());
    auto const timeout = comp.exitHintTimeoutMs();
    CHECK(timeout > 0);
    CHECK(timeout <= 1000);
}

// ============================================================================
// onHover position mapping tests (verifies screenToSourcePosition via public API)
// ============================================================================

// ============================================================================
// Mouse click-to-cursor positioning tests (verifies onEvent → handleMouseEvent)
// ============================================================================

TEST_CASE("PromptComponent.mouse_click_positions_cursor", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto config = comp.promptConfig();
    config.layout = PromptLayoutKind::SingleLine;
    comp.setPromptConfig(std::move(config));
    comp.setPrompt("$ ");
    comp.inputField().setText("Hello World");

    // Layout: HorizontalMargin(1) + leftBarWidth(1) + PaddingAfterBar(1) + promptText("$ "=2) = 5
    // Input line at row = topPadding(1) + auroraFadeHeight(0) + chromeHeight(0) = 1
    // Component-relative 1-based: text starts at column 6 (5 + 1 for 1-based)
    // Click at grapheme 5 ("W") → column = 5 + 5 + 1 = 11
    auto mousePress = core::tui::MouseEvent {
        .type = core::tui::MouseEvent::Type::Press,
        .button = 0,
        .x = 11, // 1-based component-relative: 5 (field origin) + 5 (graphemes) + 1 (1-based)
        .y = 2,  // 1-based: row 1 (0-based) + 1
        .modifiers = core::tui::Modifier::None,
    };
    auto const result = comp.onEvent(core::tui::InputEvent { mousePress });
    CHECK(result == core::tui::EventResult::Handled);
    CHECK(comp.inputField().cursor() == 5); // Byte position of "W" in "Hello World"
}

TEST_CASE("PromptComponent.mouse_click_in_prompt_area_snaps_to_col0", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto config = comp.promptConfig();
    config.layout = PromptLayoutKind::SingleLine;
    comp.setPromptConfig(std::move(config));
    comp.setPrompt("$ ");
    comp.inputField().setText("Hello");

    // Click in the prompt decoration area (before text starts)
    auto mousePress = core::tui::MouseEvent {
        .type = core::tui::MouseEvent::Type::Press,
        .button = 0,
        .x = 2, // In the bar/margin area
        .y = 2,
        .modifiers = core::tui::Modifier::None,
    };
    auto const result = comp.onEvent(core::tui::InputEvent { mousePress });
    CHECK(result == core::tui::EventResult::Handled);
    CHECK(comp.inputField().cursor() == 0); // Snapped to beginning
}

TEST_CASE("PromptComponent.mouse_click_beyond_text_snaps_to_end", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto config = comp.promptConfig();
    config.layout = PromptLayoutKind::SingleLine;
    comp.setPromptConfig(std::move(config));
    comp.setPrompt("$ ");
    comp.inputField().setText("Hi");

    // Click far beyond text end
    auto mousePress = core::tui::MouseEvent {
        .type = core::tui::MouseEvent::Type::Press,
        .button = 0,
        .x = 50, // Way past "Hi"
        .y = 2,
        .modifiers = core::tui::Modifier::None,
    };
    auto const result = comp.onEvent(core::tui::InputEvent { mousePress });
    CHECK(result == core::tui::EventResult::Handled);
    CHECK(comp.inputField().cursor() == 2); // End of "Hi"
}

TEST_CASE("PromptComponent.mouse_non_mouse_event_ignored", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    // Key events should be ignored by onEvent (handled by processInput instead)
    auto const result = comp.onEvent(charEvent('a'));
    CHECK(result == core::tui::EventResult::Ignored);
}

TEST_CASE("PromptComponent.onHover_withinText_returnsHoverInfo", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    // SingleLine layout: chromeHeight=0, topPadding=1, auroraFadeHeight=0.
    auto config = comp.promptConfig();
    config.layout = PromptLayoutKind::SingleLine;
    comp.setPromptConfig(std::move(config));
    comp.setPrompt("$ ");
    comp.inputField().setText("let x = 5");

    // totalPromptWidth = HorizontalMargin(1) + leftBarWidth(1) + PaddingAfterBar(1) + displayWidth("$ ")(2) =
    // 5 Input line at y = topPadding(1) + auroraFadeHeight(0) + chromeHeight(0) = 1 x=5 maps to first
    // character 'l' of "let" — keyword with known hover info
    auto const result = comp.onHover(5, 1);
    REQUIRE(result.has_value());
    CHECK(result->text.find("let") != std::string::npos);
}

TEST_CASE("PromptComponent.onHover_beforePrompt_returnsNullopt", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto config = comp.promptConfig();
    config.layout = PromptLayoutKind::SingleLine;
    comp.setPromptConfig(std::move(config));
    comp.setPrompt("$ ");
    comp.inputField().setText("let x = 5");

    // x=2 is within the prompt decoration area (before totalPromptWidth=5)
    auto const result = comp.onHover(2, 1);
    CHECK_FALSE(result.has_value());
}

TEST_CASE("PromptComponent.onHover_aboveInputLine_returnsNullopt", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto config = comp.promptConfig();
    config.layout = PromptLayoutKind::SingleLine;
    comp.setPromptConfig(std::move(config));
    comp.setPrompt("$ ");
    comp.inputField().setText("let x = 5");

    // y=0 is the top padding row, before the input line at y=1
    auto const result = comp.onHover(5, 0);
    CHECK_FALSE(result.has_value());
}

TEST_CASE("PromptComponent.onHover_belowInputLine_returnsNullopt", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto config = comp.promptConfig();
    config.layout = PromptLayoutKind::SingleLine;
    comp.setPromptConfig(std::move(config));
    comp.setPrompt("$ ");
    comp.inputField().setText("let x = 5");

    // y=2 is below the single input line (at y=1)
    auto const result = comp.onHover(5, 2);
    CHECK_FALSE(result.has_value());
}

// ============================================================================
// OSC 8 hyperlink regions on the prompt path
// ============================================================================

TEST_CASE("PromptComponent.gradient_path_registers_a_single_hyperlink_region", "[prompt]")
{
    // The load-bearing case: the default preset gradients the path, and gradient() rebuilds the
    // segments from scratch — one per grapheme cluster. If the URI were not propagated across
    // that split the link would vanish; if it were propagated but not coalesced, the path would
    // become one link per character.
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto config = comp.promptConfig();
    config.infoLineModules = { "path" };
    config.colorOverrides.path =
        ColorSpec { .colors = { core::tui::RgbColor { .r = 0x50, .g = 0x78, .b = 0xFF },
                                core::tui::RgbColor { .r = 0x00, .g = 0xDC, .b = 0xC8 } } };
    comp.setPromptConfig(std::move(config));

    auto ctx = PromptContext {};
    ctx.cwd = "/home/alice/projects";
    ctx.homePath = "/home/alice";
    ctx.hostname = "box";
    ctx.hyperlinks = true;
    comp.setPromptContext(std::move(ctx));

    auto buffer = core::tui::Buffer(8, 80);
    auto canvas = core::tui::Canvas(
        buffer, core::tui::Rect { .x = 0, .y = 0, .width = 80, .height = 8 }, core::tui::currentTheme());
    comp.render(canvas);

    auto const links = buffer.hyperlinks();
    REQUIRE(links.size() == 1);
    CHECK(links[0].uri == "file://box/home/alice/projects");
    CHECK(links[0].cellArea.height == 1);
    // "~/projects" is 10 columns wide.
    CHECK(links[0].cellArea.width == 10);

    // Prove the gradient split really happened, so the single region is not an artifact of the
    // path having been rendered as one solid segment.
    auto const* const first = buffer.cellAt({ .x = links[0].cellArea.x, .y = links[0].cellArea.y });
    auto const* const last = buffer.cellAt({ .x = links[0].cellArea.right() - 1, .y = links[0].cellArea.y });
    REQUIRE(first != nullptr);
    REQUIRE(last != nullptr);
    CHECK(first->style.fg != last->style.fg);
}

TEST_CASE("PromptComponent.path_hyperlink_omitted_when_disabled", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto config = comp.promptConfig();
    config.infoLineModules = { "path" };
    comp.setPromptConfig(std::move(config));

    auto ctx = PromptContext {};
    ctx.cwd = "/home/alice/projects";
    ctx.hostname = "box";
    ctx.hyperlinks = false;
    comp.setPromptContext(std::move(ctx));

    auto buffer = core::tui::Buffer(8, 80);
    auto canvas = core::tui::Canvas(
        buffer, core::tui::Rect { .x = 0, .y = 0, .width = 80, .height = 8 }, core::tui::currentTheme());
    comp.render(canvas);

    CHECK(buffer.hyperlinks().empty());
}

TEST_CASE("PromptComponent.solid_color_path_registers_one_region", "[prompt]")
{
    // Without a gradient the path is a single segment; the region must still be exactly one.
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto config = comp.promptConfig();
    config.infoLineModules = { "path" };
    config.colorOverrides.path =
        ColorSpec { .colors = { core::tui::RgbColor { .r = 0xFF, .g = 0x66, .b = 0x00 } } };
    comp.setPromptConfig(std::move(config));

    auto ctx = PromptContext {};
    ctx.cwd = "/tmp/x";
    ctx.hostname = "box";
    ctx.hyperlinks = true;
    comp.setPromptContext(std::move(ctx));

    auto buffer = core::tui::Buffer(8, 80);
    auto canvas = core::tui::Canvas(
        buffer, core::tui::Rect { .x = 0, .y = 0, .width = 80, .height = 8 }, core::tui::currentTheme());
    comp.render(canvas);

    auto const links = buffer.hyperlinks();
    REQUIRE(links.size() == 1);
    CHECK(links[0].uri == "file://box/tmp/x");
    CHECK(links[0].cellArea.width == 6); // "/tmp/x"
}

TEST_CASE("PromptComponent.preset_switch_does_not_resurrect_disabled_hyperlinks", "[prompt]")
{
    // Switching presets replaces the whole PromptConfig. If the enable flag lived there it would
    // silently come back on, re-enabling links the user had turned off — so it lives on the
    // context, which the shell refreshes from its own state each prompt cycle.
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto config = comp.promptConfig();
    config.infoLineModules = { "path" };
    comp.setPromptConfig(std::move(config));

    auto ctx = PromptContext {};
    ctx.cwd = "/tmp/x";
    ctx.hostname = "box";
    ctx.hyperlinks = false;
    comp.setPromptContext(std::move(ctx));

    // A preset switch, as `shell_prompt_preset <- ...` performs it.
    auto preset = promptPreset("powerline", core::tui::ColorScheme::Dark);
    preset.infoLineModules = { "path" };
    comp.setPromptConfig(std::move(preset));

    auto buffer = core::tui::Buffer(8, 80);
    auto canvas = core::tui::Canvas(
        buffer, core::tui::Rect { .x = 0, .y = 0, .width = 80, .height = 8 }, core::tui::currentTheme());
    comp.render(canvas);

    CHECK(buffer.hyperlinks().empty());
}

// ============================================================================
// Semantic prompt zones (OSC 133) as row marks
// ============================================================================

namespace
{

using shellintegration::PromptZone;

/// @brief Readable stand-in for each zone's escape sequence.
std::string fakeZoneSequence(PromptZone zone)
{
    switch (zone)
    {
        case PromptZone::Start: return "<A>";
        case PromptZone::Prompt: return "<P>";
        case PromptZone::Continuation: return "<S>";
        case PromptZone::RightPrompt: return "<R>";
        case PromptZone::Input: return "<B>";
    }
    return {};
}

/// @brief A mark as a comparable value: (row, column, sequence).
using MarkTuple = std::tuple<int, int, std::string>;

/// @brief Renders @p comp into a fresh 80x12 buffer and returns its marks in registration order.
std::vector<MarkTuple> renderMarks(PromptComponent& comp)
{
    auto buffer = core::tui::Buffer(12, 80);
    auto canvas = core::tui::Canvas(
        buffer, core::tui::Rect { .x = 0, .y = 0, .width = 80, .height = 12 }, core::tui::currentTheme());
    comp.render(canvas);
    auto result = std::vector<MarkTuple> {};
    for (auto const& mark: buffer.marks())
        result.emplace_back(mark.row, mark.column, mark.sequence);
    return result;
}

/// @brief Configures @p comp with the given layout and spacing, no info modules, and fake zones.
void configureMarkedPrompt(PromptComponent& comp, PromptLayoutKind layout, int spacing)
{
    auto config = comp.promptConfig();
    config.layout = layout;
    config.promptSpacing = spacing;
    config.infoLineModules = {};
    comp.setPromptConfig(std::move(config));
    comp.setZoneSequences(fakeZoneSequence);
}

} // namespace

TEST_CASE("PromptComponent.marks_two_line_spacing_1", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    configureMarkedPrompt(comp, PromptLayoutKind::TwoLine, 1);
    comp.beginNewPrompt();
    auto const col = comp.inputTextStartColumn();
    CHECK(col == 5); // margin 1 + bar 1 + padding 1 + "> "
    CHECK(renderMarks(comp)
          == std::vector<MarkTuple> {
              { 1, 0, "<A>" },
              { 2, 0, "<S>" },
              { 2, col, "<B>" },
          });
}

TEST_CASE("PromptComponent.marks_single_line_spacing_0", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    configureMarkedPrompt(comp, PromptLayoutKind::SingleLine, 0);
    comp.beginNewPrompt();
    auto const col = comp.inputTextStartColumn();
    CHECK(renderMarks(comp)
          == std::vector<MarkTuple> {
              { 0, 0, "<A>" },
              { 0, col, "<B>" },
          });
}

TEST_CASE("PromptComponent.marks_boxed_with_aurora", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    configureMarkedPrompt(comp, PromptLayoutKind::Boxed, 1);
    auto config = comp.promptConfig();
    config.auroraBackground = { core::tui::RgbColor { .r = 0x10, .g = 0x20, .b = 0x30 },
                                core::tui::RgbColor { .r = 0x30, .g = 0x20, .b = 0x10 } };
    config.enableSixelFade = true;
    comp.setPromptConfig(std::move(config));
    auto ctx = PromptContext {};
    ctx.cellPixelWidth = 8;
    ctx.cellPixelHeight = 16;
    comp.setPromptContext(std::move(ctx));
    REQUIRE(comp.auroraFadeHeight() == 1);
    REQUIRE(comp.chromeHeight() == 3);

    comp.beginNewPrompt();
    auto const col = comp.inputTextStartColumn();
    // Row 0: top padding, row 1: aurora fade, row 2: first prompt row, rows 3-4: box chrome, row 5: input.
    CHECK(renderMarks(comp)
          == std::vector<MarkTuple> {
              { 2, 0, "<A>" },
              { 3, 0, "<S>" },
              { 4, 0, "<S>" },
              { 5, 0, "<S>" },
              { 5, col, "<B>" },
          });
}

TEST_CASE("PromptComponent.marks_multiline_input", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    configureMarkedPrompt(comp, PromptLayoutKind::TwoLine, 1);
    comp.setMultiline(true);
    comp.inputField().setText("a\nb\nc");
    REQUIRE(comp.inputField().lineCount() == 3);
    comp.beginNewPrompt();
    auto const col = comp.inputTextStartColumn();
    CHECK(renderMarks(comp)
          == std::vector<MarkTuple> {
              { 1, 0, "<A>" },
              { 2, 0, "<S>" },
              { 2, col, "<B>" },
              { 3, 0, "<S>" },
              { 3, col, "<B>" },
              { 4, 0, "<S>" },
              { 4, col, "<B>" },
          });
}

TEST_CASE("PromptComponent.no_refresh_without_a_line_of_modules", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    auto const useLayout = [&](PromptLayoutKind layout) {
        auto config = comp.promptConfig();
        config.layout = layout;
        comp.setPromptConfig(std::move(config));
    };
    useLayout(PromptLayoutKind::TwoLine);
    // With the focus, all modules are due.
    comp.setTerminalFocused(false);
    comp.setTerminalFocused(true);
    CHECK(comp.moduleRefreshTimeoutMs() == 0);
    // Nothing draws them now, so waiting for no time at all would never end.
    useLayout(PromptLayoutKind::SingleLine);
    CHECK(comp.moduleRefreshTimeoutMs() == -1);
    useLayout(PromptLayoutKind::TwoLine);
    CHECK(comp.moduleRefreshTimeoutMs() == 0);
}

TEST_CASE("PromptComponent.marks_right_prompt", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    configureMarkedPrompt(comp, PromptLayoutKind::TwoLine, 1);
    auto config = comp.promptConfig();
    config.rightPromptModules = { "hostname" };
    comp.setPromptConfig(std::move(config));
    auto ctx = PromptContext {};
    ctx.hostname = "box";
    comp.setPromptContext(std::move(ctx));

    comp.beginNewPrompt();
    auto const col = comp.inputTextStartColumn();
    // "box" is right-aligned against the 1-column right margin: 80 - 1 - 3.
    CHECK(renderMarks(comp)
          == std::vector<MarkTuple> {
              { 1, 0, "<A>" },
              { 1, 76, "<R>" },
              { 2, 0, "<S>" },
              { 2, col, "<B>" },
          });
}

TEST_CASE("PromptComponent.marks_full_redraw_no_second_start", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    configureMarkedPrompt(comp, PromptLayoutKind::TwoLine, 1);
    comp.beginNewPrompt();
    auto const col = comp.inputTextStartColumn();
    auto const first = renderMarks(comp);
    REQUIRE(!first.empty());
    CHECK(first.front() == MarkTuple { 1, 0, "<A>" });

    CHECK(renderMarks(comp)
          == std::vector<MarkTuple> {
              { 1, 0, "<P>" },
              { 2, 0, "<S>" },
              { 2, col, "<B>" },
          });
}

TEST_CASE("PromptComponent.marks_suppressed_zone", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    configureMarkedPrompt(comp, PromptLayoutKind::TwoLine, 1);
    comp.setZoneSequences([](PromptZone zone) {
        return zone == PromptZone::Continuation ? std::string {} : fakeZoneSequence(zone);
    });
    comp.beginNewPrompt();
    auto const col = comp.inputTextStartColumn();
    CHECK(renderMarks(comp)
          == std::vector<MarkTuple> {
              { 1, 0, "<A>" },
              { 2, col, "<B>" },
          });
}

TEST_CASE("PromptComponent.marks_dynamic_indicator", "[prompt]")
{
    // A dynamic indicator replaces the static prompt string for the frame; the input zone must
    // start where the input field actually draws the text, after the indicator's own width.
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    configureMarkedPrompt(comp, PromptLayoutKind::TwoLine, 1);
    comp.setPrompt("> ");
    auto config = comp.promptConfig();
    config.indicatorFn = "myIndicator";
    comp.setPromptConfig(std::move(config));
    comp.setDynamicFieldResolver([](std::string const& fnName) -> std::optional<std::string> {
        if (fnName == "myIndicator")
            return "endo>>> ";
        return std::nullopt;
    });

    comp.beginNewPrompt();
    // margin 1 + bar 1 + padding 1 + "endo>>> " (8), not the 2 columns of "> ".
    auto constexpr InputColumn = 11;
    CHECK(renderMarks(comp)
          == std::vector<MarkTuple> {
              { 1, 0, "<A>" },
              { 2, 0, "<S>" },
              { 2, InputColumn, "<B>" },
          });
    CHECK(comp.inputTextStartColumn() == InputColumn);
}

// ============================================================================
// Click-to-move from a lone press (kitty and Ghostty report it with click_events=1, even with
// mouse tracking off; kitty never sends the matching release)
// ============================================================================

namespace
{

/// @brief A left-button press at the 0-based component cell (@p column, @p row); no release follows.
core::tui::InputEvent loneLeftPress(int column, int row)
{
    return core::tui::MouseEvent { .type = core::tui::MouseEvent::Type::Press,
                                   .button = 0,
                                   .x = column + 1,
                                   .y = row + 1,
                                   .modifiers = core::tui::Modifier::None };
}

} // namespace

TEST_CASE("PromptComponent.click_press_without_release_moves_cursor", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    configureMarkedPrompt(comp, PromptLayoutKind::TwoLine, 1);
    comp.beginNewPrompt();
    for (auto const ch: std::string_view("hello world"))
        (void) comp.processInput(charEvent(ch));
    REQUIRE(comp.inputField().text() == "hello world");

    // Two-line layout with spacing 1: top padding (1) + info row (1) puts the input line on row 2.
    auto const inputRow = 2;
    auto const result = comp.onEvent(loneLeftPress(comp.inputTextStartColumn() + 3, inputRow));
    CHECK(result == core::tui::EventResult::Handled);
    CHECK(comp.inputField().cursor() == 3);

    (void) comp.processInput(charEvent('X'));
    CHECK(comp.inputField().text() == "helXlo world");
    CHECK_FALSE(comp.inputField().hasSelection());
}

TEST_CASE("PromptComponent.click_on_chrome_snaps_to_input", "[prompt]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    configureMarkedPrompt(comp, PromptLayoutKind::TwoLine, 1);
    comp.beginNewPrompt();
    comp.inputField().setMultiline(true);
    comp.inputField().setText("first\nsecond");
    comp.inputField().setCursor(comp.inputField().text().size());
    REQUIRE(comp.inputField().cursorLine() == 1);

    // Row 1 is the info row, above the first input line.
    auto const infoRow = 1;
    auto const result = comp.onEvent(loneLeftPress(comp.inputTextStartColumn() + 2, infoRow));
    CHECK(result == core::tui::EventResult::Handled);
    CHECK(comp.inputField().cursorLine() == 0);
    CHECK(comp.inputField().cursor() == 2);
}

// ============================================================================
// The seam between the prompt and the language of the line
// ============================================================================

namespace
{

/// A language in which `bad` is a mistake, everything is a number, and `chosen` fits everywhere.
class TestLanguage final: public LineLanguage
{
  public:
    [[nodiscard]] std::vector<core::tui::HighlightCategory> coloursOf(std::string_view text) override
    {
        return std::vector(text.size(), core::tui::HighlightCategory::Number);
    }

    [[nodiscard]] std::vector<LineMistake> mistakesIn(std::string const& text) override
    {
        auto const start = text.find("bad");
        if (start == std::string::npos)
            return {};
        auto const column = static_cast<int>(start);
        return { { .start = { .line = 0, .character = column },
                   .end = { .line = 0, .character = column + 3 },
                   .severity = severity,
                   .message = "this is bad",
                   .suggestions = { "write good" } } };
    }

    [[nodiscard]] bool isIncomplete(std::string const& text) override { return text.starts_with("more"); }

    [[nodiscard]] std::optional<std::string> describe(std::string const& /*text*/, TextPlace place) override
    {
        return "place " + std::to_string(place.character);
    }

    [[nodiscard]] bool canComplete() const override { return true; }

    [[nodiscard]] std::vector<core::tui::completer::CompletionItem> complete(std::string_view /*text*/,
                                                                             std::size_t /*cursor*/) override
    {
        return { { .text = "chosen" } };
    }

    [[nodiscard]] std::optional<std::string> suggest(std::string_view /*text*/,
                                                     std::size_t /*cursor*/) override
    {
        return " and more";
    }

    [[nodiscard]] std::string wordBefore(std::string_view /*text*/, std::size_t /*cursor*/) override
    {
        return {};
    }

    [[nodiscard]] EditedLine inserted(std::string_view text,
                                      std::size_t cursor,
                                      std::string_view candidate) override
    {
        auto line = std::string { text.substr(0, cursor) } + "<" + std::string { candidate } + ">";
        auto const end = line.size();
        return { .text = line.append(text.substr(cursor)), .cursor = end };
    }

    [[nodiscard]] std::set<std::string> const& builtinCommandNames() const override { return _builtins; }

    [[nodiscard]] std::vector<std::string> takeCompletionErrors() override { return {}; }

    MistakeSeverity severity = MistakeSeverity::Error; ///< How bad `bad` is.

  private:
    std::set<std::string> _builtins;
};

/// Draws a prompt.
/// @param comp The prompt.
/// @return What it looks like.
core::tui::Buffer drawn(PromptComponent& comp)
{
    auto buffer = core::tui::Buffer(8, 80);
    auto canvas = core::tui::Canvas(
        buffer, core::tui::Rect { .x = 0, .y = 0, .width = 80, .height = 8 }, core::tui::currentTheme());
    comp.render(canvas);
    return buffer;
}

/// Draws a prompt until its mistakes are known, which are looked for after a pause.
/// @param comp The prompt.
/// @return What it looks like.
core::tui::Buffer drawnAfterPause(PromptComponent& comp)
{
    (void) drawn(comp);
    std::this_thread::sleep_for(std::chrono::milliseconds(320));
    return drawn(comp);
}

/// Gives a prompt an input and no info line.
/// @param comp The prompt.
/// @param text The input.
void type(PromptComponent& comp, std::string_view text)
{
    auto config = comp.promptConfig();
    config.layout = PromptLayoutKind::SingleLine;
    comp.setPromptConfig(std::move(config));
    comp.setPrompt("$ ");
    comp.inputField().setText(text);
}

constexpr auto InputRow = 1; ///< Where type() has its input, from 0.

} // namespace

TEST_CASE("PromptComponent.language_colours_and_underlines_the_input", "[prompt][language]")
{
    auto language = TestLanguage {};
    auto comp = PromptComponent { language };
    type(comp, "a bad b");
    auto const start = comp.inputTextStartColumn();

    auto const buffer = drawnAfterPause(comp);

    auto const styleAt = [&](int column) {
        auto const* const cell = buffer.cellAt({ .x = start + column, .y = InputRow });
        REQUIRE(cell != nullptr);
        return cell->style;
    };
    auto const number = core::tui::categoryColorFromIndex(
        static_cast<int>(core::tui::HighlightCategory::Number), core::tui::currentTheme().syntaxColors);
    CHECK(styleAt(0).fg == core::tui::Color { number });
    CHECK(styleAt(0).underlineStyle == core::tui::UnderlineStyle::None);
    CHECK(styleAt(2).underlineStyle == core::tui::UnderlineStyle::Curly);
    CHECK(styleAt(4).underlineStyle == core::tui::UnderlineStyle::Curly);
    CHECK(styleAt(5).underlineStyle == core::tui::UnderlineStyle::None);
}

TEST_CASE("PromptComponent.language_explains_what_the_mouse_is_on", "[prompt][language]")
{
    auto language = TestLanguage {};
    language.severity = MistakeSeverity::Note; // not underlined, but explained
    auto comp = PromptComponent { language };
    type(comp, "a bad b");
    (void) drawnAfterPause(comp);
    auto const start = comp.inputTextStartColumn();

    auto const mistake = comp.onHover(start + 3, InputRow);
    REQUIRE(mistake.has_value());
    CHECK(mistake->text == "this is bad\nhint: write good");

    auto const other = comp.onHover(start + 6, InputRow);
    REQUIRE(other.has_value());
    CHECK(other->text == "place 6");
}

TEST_CASE("PromptComponent.language_inserts_the_completion", "[prompt][language]")
{
    auto language = TestLanguage {};
    auto comp = PromptComponent { language };
    type(comp, "a b");

    (void) comp.processInput(tabEvent());

    CHECK(comp.text() == "a b<chosen>");
}

TEST_CASE("PromptComponent.language_of_corevm_finds_mistakes", "[prompt][language]")
{
    auto coreVm = CoreVmLineLanguage {};
    auto comp = PromptComponent { coreVm };
    type(comp, "let x = )");
    (void) drawnAfterPause(comp);
    auto const start = comp.inputTextStartColumn();

    auto const mistake = comp.onHover(start + 8, InputRow);

    REQUIRE(mistake.has_value());
    CHECK(mistake->contentType == core::tui::TooltipContentType::PlainText);
    CHECK_FALSE(mistake->text.empty());
}

TEST_CASE("PromptComponent.enter_goes_on_with_an_incomplete_line", "[prompt][language]")
{
    auto const enter =
        core::tui::KeyEvent { .key = core::tui::KeyCode::Enter, .modifiers = core::tui::Modifier::None };
    auto language = TestLanguage {};
    auto comp = PromptComponent { language };
    comp.setMultiline(true);

    type(comp, "enough");
    CHECK(comp.processInput(enter) == PromptComponent::Action::Submit);

    type(comp, "more");
    CHECK(comp.processInput(enter) == PromptComponent::Action::Changed);
    CHECK(comp.text() == "more\n");
    // Nothing more comes.
    CHECK(comp.processInput(enter) == PromptComponent::Action::Submit);
    CHECK(comp.text() == "more\n");
}

TEST_CASE("PromptComponent.completion_leaves_the_cursor_behind_the_word", "[prompt][language]")
{
    auto language = TestLanguage {};
    auto comp = PromptComponent { language };
    type(comp, "a b");
    comp.inputField().setCursor(1);

    (void) comp.processInput(tabEvent());

    CHECK(comp.text() == "a<chosen> b");
    CHECK(comp.inputField().cursor() == std::string_view { "a<chosen>" }.size());
}

TEST_CASE("PromptComponent.two_tabs_with_text_in_between_are_no_double_tab", "[prompt][language]")
{
    auto language = TestLanguage {};
    auto comp = PromptComponent { language };
    type(comp, "a");
    (void) comp.processInput(tabEvent());
    type(comp, "b");
    (void) comp.processInput(tabEvent());
    CHECK(comp.text() == "b<chosen>");

    // This one asks for the list, so nothing is put in.
    (void) comp.processInput(tabEvent());
    CHECK(comp.text() == "b<chosen>");
}

TEST_CASE("CoreVmLineLanguage.inserted_tells_where_the_word_ends", "[prompt][language]")
{
    auto language = CoreVmLineLanguage {};
    auto const line = language.inserted("cat my b", 6, "my file");
    CHECK(line.text == "cat \"my file\" b");
    CHECK(line.cursor == std::string_view { "cat \"my file\"" }.size());
}

TEST_CASE("PromptComponent.a_waiting_prompt_changes_only_with_its_clock", "[prompt]")
{
    // What is drawn while nothing is typed: every `true` is a frame that the terminal gets.
    struct Row
    {
        std::vector<std::string> right; ///< The modules on the right of the line above the input.
        int width = 0;
        int framesPerSecond = 0;
    };

    for (auto const& [right, width, framesPerSecond]: {
             Row { .right = {}, .width = 80, .framesPerSecond = 0 },
             Row { .right = { "clock" }, .width = 80, .framesPerSecond = 1 },
             Row { .right = { "clock" }, .width = 8, .framesPerSecond = 0 }, // No room for it.
         })
    {
        CAPTURE(right.size(), width);
        auto coreVm = CoreVmLineLanguage {};
        auto comp = PromptComponent { coreVm };
        auto config = comp.promptConfig();
        config.layout = PromptLayoutKind::TwoLine;
        config.infoLineModules = {};
        config.rightPromptModules = right;
        comp.setPromptConfig(std::move(config));
        comp.setPromptContext(PromptContext {});

        auto buffer = core::tui::Buffer(8, width);
        auto canvas = core::tui::Canvas(buffer,
                                        core::tui::Rect { .x = 0, .y = 0, .width = width, .height = 8 },
                                        core::tui::currentTheme());
        comp.render(canvas);
        CHECK_FALSE(comp.updateWhileWaiting());

        std::this_thread::sleep_for(std::chrono::milliseconds { 1100 }); // The clock shows seconds.
        auto frames = 0;
        for (auto wake = 0; wake < 3; ++wake)
            if (comp.updateWhileWaiting())
            {
                ++frames;
                comp.render(canvas);
            }
        CHECK(frames == framesPerSecond);

        // What has changed for another reason is drawn once.
        comp.markStale();
        CHECK(comp.updateWhileWaiting());
        comp.render(canvas);
        CHECK_FALSE(comp.updateWhileWaiting());
    }
}
