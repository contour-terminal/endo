// SPDX-License-Identifier: Apache-2.0
#include "MockClipboard.hpp"

#include <core/Escape.hpp>

#include <array>
#include <format>

#include "OutputCheck.hpp"

namespace endo::test
{

namespace
{
    /// One terminal a `# mock-clipboard:` directive can name.
    struct MockClipboardTerminal
    {
        std::string_view name;
        core::tui::testing::TerminalPresence presence;
        std::optional<int> decModeStatus;            ///< Answer to the OSC 5522 probe; nullopt: none.
        std::optional<std::string_view> writeStatus; ///< OSC 5522 write status; nullopt: none.
    };

    /// The terminals `clip` is tested against. osc52 is the default: it answers the probe with
    /// "unknown mode", as most terminals do.
    constexpr auto MockClipboardTerminals = std::array {
        MockClipboardTerminal { .name = "osc52",
                                .presence = core::tui::testing::TerminalPresence::Present,
                                .decModeStatus = 0,
                                .writeStatus = std::nullopt },
        MockClipboardTerminal { .name = "osc5522",
                                .presence = core::tui::testing::TerminalPresence::Present,
                                .decModeStatus = 2,
                                .writeStatus = "DONE" },
        MockClipboardTerminal { .name = "deny",
                                .presence = core::tui::testing::TerminalPresence::Present,
                                .decModeStatus = 2,
                                .writeStatus = "EPERM" },
        MockClipboardTerminal { .name = "silent",
                                .presence = core::tui::testing::TerminalPresence::Present,
                                .decModeStatus = 2,
                                .writeStatus = std::nullopt },
        MockClipboardTerminal { .name = "none",
                                .presence = core::tui::testing::TerminalPresence::Absent,
                                .decModeStatus = std::nullopt,
                                .writeStatus = std::nullopt },
    };
} // namespace

std::optional<core::tui::testing::ScriptedTerminal> mockClipboardTerminal(std::string_view name)
{
    for (auto const& row: MockClipboardTerminals)
    {
        if (row.name != name)
            continue;
        auto terminal = core::tui::testing::ScriptedTerminal {};
        terminal.presence = row.presence;
        terminal.decModeStatus = row.decModeStatus;
        if (row.writeStatus)
            terminal.writeStatus = std::string(*row.writeStatus);
        return terminal;
    }
    return std::nullopt;
}

std::optional<std::string> checkClipboardExpectations(TestFile const& testFile,
                                                      core::tui::testing::ScriptedTerminal const& terminal)
{
    if (!testFile.expectedClipboard.empty())
    {
        auto const expected = core::unescape(joinExpectedOutput(testFile.expectedClipboard));
        if (auto const actual = terminal.decodedPayload(); actual != expected)
            return std::format(R"(Clipboard mismatch: expected "{}", got "{}")",
                               escapeForDisplay(expected),
                               escapeForDisplay(actual));
    }
    if (testFile.expectedClipboardType && terminal.mimeType() != *testFile.expectedClipboardType)
        return std::format(R"(Clipboard MIME type mismatch: expected "{}", got "{}")",
                           *testFile.expectedClipboardType,
                           terminal.mimeType());
    if (testFile.expectedClipboardTarget)
    {
        auto const actual = terminal.target()
                                .transform([](core::tui::ClipboardTarget target) {
                                    return target == core::tui::ClipboardTarget::Primary
                                               ? std::string_view { "primary" }
                                               : std::string_view { "clipboard" };
                                })
                                .value_or("nothing");
        if (actual != *testFile.expectedClipboardTarget)
            return std::format(R"(Clipboard target mismatch: expected "{}", got "{}")",
                               *testFile.expectedClipboardTarget,
                               actual);
    }
    return std::nullopt;
}

} // namespace endo::test
