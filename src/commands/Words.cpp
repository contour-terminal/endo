// SPDX-License-Identifier: Apache-2.0
#include <commands/Words.hpp>

namespace endo::commands
{

std::string home(std::string_view user,
                 core::Environment const& environment,
                 platform::SystemInformation const& system)
{
    return system.homeDirectory(user, environment).value_or("~" + std::string { user });
}

std::string endLine(std::string_view text)
{
    auto result = std::string { text };
    if (!text.empty() && !text.ends_with('\n'))
        result += '\n';
    return result;
}

} // namespace endo::commands
