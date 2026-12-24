// SPDX-License-Identifier: Apache-2.0
#include "LogCategories.hpp"

#include "LogConfig.hpp"

namespace endo::log
{

core::log::Category& shellDebug()
{
    static auto instance =
        core::log::Category("shell.debug", "Shell execution debug output", categoryState("shell.debug"));
    return instance;
}

core::log::Category& pipe()
{
    static auto instance = core::log::Category("pipe", "Unix pipe operations", categoryState("pipe"));
    return instance;
}

void registerAllCategories()
{
    // Force initialization of all categories by calling the accessors
    (void) shellDebug();
    (void) pipe();
}

} // namespace endo::log
