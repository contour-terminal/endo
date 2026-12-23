// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <expected>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <codegen/CompiledModule.hpp>

namespace endo::runtime
{

/// Finds the order in which modules have to be given to Session::run(): each once, after those it imports,
/// which are taken in the order of its import lines. The caller has to stop at the first one that does not
/// complete: those after it may use values that it never got to.
/// @param modules The modules, in any order. Those that no other one imports, such as a script, are taken in
///                the order in which they stand here; for all others only the import lines count.
/// @param isLoaded Tells the modules that the session has already: Session::isLoaded(). They are left out,
/// and
///                 need not be among @p modules. By default there are none.
/// @return Their positions in @p modules; or a message, if a module is missing or imports itself, also
/// through
///         others, or if two have the same name.
[[nodiscard]] std::expected<std::vector<std::size_t>, std::string> initialisationOrder(
    std::span<codegen::CompiledModule const> modules,
    std::function<bool(std::string_view)> const& isLoaded = [](std::string_view) { return false; });

} // namespace endo::runtime
