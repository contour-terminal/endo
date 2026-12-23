// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <vector>

#include <codegen/CompiledModule.hpp>

namespace endo::runtime
{

/// Finds the order in which modules have to be given to Session::run(): each once, after those it imports,
/// which are taken in the order of its import lines.
/// @param modules The modules, in any order. Those that no other one imports, such as a script, run in the
/// order
///                they stand here.
/// @return Their positions in @p modules; or a message, if a module is missing or imports itself, also
/// through
///         others.
[[nodiscard]] std::expected<std::vector<std::size_t>, std::string> initialisationOrder(
    std::span<codegen::CompiledModule const> modules);

} // namespace endo::runtime
