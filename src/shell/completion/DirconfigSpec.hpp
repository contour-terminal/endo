// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/completion/CommandSpec.hpp>

#include <commands/Table.hpp>

namespace endo
{

/// @brief Creates the dirconfig CommandSpec with subcommand definitions.
///
/// Defines subcommands: allow, deny, list, revoke, reload.
/// Subcommands that accept a path (allow, deny, revoke) complete directory paths.
/// @param language The language of the shell; that of CoreVM does not ask, so it has no `--yes`.
[[nodiscard]] CommandSpec createDirconfigSpec(commands::Availability language);

} // namespace endo
