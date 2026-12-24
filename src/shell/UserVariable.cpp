// SPDX-License-Identifier: Apache-2.0
#include <shell/ShellIntegrationSequences.hpp>
#include <shell/UserVariable.hpp>

#include <tuple>

#include <platform/Streams.hpp>

namespace endo
{

std::string userVariableText(core::Environment const& environment,
                             std::string_view name,
                             std::string_view value)
{
    auto text = shellintegration::userVarSequence(name, value);
    return shellintegration::detectTerminalQuirks(environment).insideTmux
               ? shellintegration::tmuxPassthrough(text)
               : text;
}

void writeUserVariable(core::platform::NativeHandle output,
                       core::Environment const& environment,
                       std::string_view name,
                       std::string_view value)
{
    if (core::platform::isTerminal(output))
        std::ignore = platform::writeAll(output, userVariableText(environment, name, value));
}

} // namespace endo
