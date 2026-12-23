// SPDX-License-Identifier: Apache-2.0
#ifndef NOMINMAX
    #define NOMINMAX
#endif
#include <windows.h>

#include <commands/NativeTerminal.hpp>

namespace endo::commands
{

std::unique_ptr<JobTerminal> nativeJobTerminal(core::platform::NativeHandle /*terminal*/)
{
    return nullptr;
}

TerminalProperties nativeTerminalProperties(core::platform::NativeHandle input,
                                            core::platform::NativeHandle output)
{
    auto properties = TerminalProperties { .inputIsTerminal = core::platform::isTerminal(input) };
    auto screen = CONSOLE_SCREEN_BUFFER_INFO {};
    if (GetConsoleScreenBufferInfo(output, &screen) != 0)
    {
        properties.columns = screen.srWindow.Right - screen.srWindow.Left + 1;
        properties.rows = screen.srWindow.Bottom - screen.srWindow.Top + 1;
    }
    return properties;
}

} // namespace endo::commands
