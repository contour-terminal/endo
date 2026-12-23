// SPDX-License-Identifier: Apache-2.0
#include <shell/SixelCapability.hpp>
#include <shell/TTY.hpp>
#include <shell/engine/TerminalSurroundings.hpp>
#include <shell/ui/SyntaxHighlighter.hpp>

#include <core/platform/Types.hpp>

#include <platform/InstallPaths.hpp>

namespace endo::engine
{

program::System::Surroundings surroundingsOf(TTY& tty,
                                             SixelCapabilityProvider& sixel,
                                             core::platform::ProcessEnvironment& variables,
                                             core::platform::WorkingDirectory& directory,
                                             std::span<char const* const> arguments)
{
    auto const size = tty.getSize().value_or(TerminalSize {});
    return {
        .variables = variables,
        .directory = directory,
        .terminal = { .columns = size.cols,
                      .rows = size.rows,
                      .widthInPixels = size.xpixel,
                      .heightInPixels = size.ypixel,
                      .inputIsTerminal = tty.isTerminal(),
                      .hyperlinks = true,
                      .sixel = [&sixel] { return sixel.supportsSixel(); } },
        .standard = { .input = tty.inputFd(), .output = tty.outputFd(), .errors = tty.errorFd() },
        .endoProgram = platform::executablePath().value_or("endo"),
        .colors = core::platform::isTerminal(tty.outputFd()) ? runtime::natives::Colors::Yes
                                                             : runtime::natives::Colors::No,
        .arguments = { arguments.begin(), arguments.end() },
        .languages = { endoLanguageDefinition() },
    };
}

} // namespace endo::engine
