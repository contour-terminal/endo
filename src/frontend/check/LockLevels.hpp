// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string_view>
#include <unordered_map>

#include <frontend/check/Resolver.hpp>

namespace endo::frontend
{

/// @param name The name of a built-in function.
/// @return Whether it takes a lock while it runs a function: `Lock.read` or `Lock.change`.
[[nodiscard]] bool takesLock(std::string_view name) noexcept;

/// Finds the levels of the locks that a file takes, as far as the source shows them: the lock is a name of
/// the top level, and that is defined by `Lock.make`, or by `Lock.at` with a number.
/// @param file The file.
/// @return By the name of the function that takes the lock. A level that is not there is only known when the
/// program
///         runs.
[[nodiscard]] std::unordered_map<syntax::NodeId, uint32_t> lockLevelsIn(ResolvedFile const& file);

} // namespace endo::frontend
