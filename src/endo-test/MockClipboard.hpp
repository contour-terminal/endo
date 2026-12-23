// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/tui/testing/ScriptedTerminalChannel.hpp>

#include <optional>
#include <string>
#include <string_view>

#include "TestFileParser.hpp"

namespace endo::test
{

/// The terminal of a test that names none with `# mock-clipboard:`.
inline constexpr auto DefaultClipboardTerminal = std::string_view { "osc52" };

/// The scripted terminal that `clip` talks to in a test, so that it never talks to the one running the tests.
/// @param name What `# mock-clipboard:` says.
/// @return The terminal, or nothing for a name that stands for none.
[[nodiscard]] std::optional<core::tui::testing::ScriptedTerminal> mockClipboardTerminal(
    std::string_view name);

/// Checks the `# expect-clipboard*` directives against what the scripted terminal received.
/// @return A failure message, or nothing when every expectation holds.
[[nodiscard]] std::optional<std::string> checkClipboardExpectations(
    TestFile const& testFile, core::tui::testing::ScriptedTerminal const& terminal);

} // namespace endo::test
