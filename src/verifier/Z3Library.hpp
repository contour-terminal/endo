// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>

#include <verifier/ScriptRunner.hpp>

/// @file Z3Library.hpp
/// Z3, which comes with endo. It is loaded only by who asks it, since it is large.
namespace endo::verifier
{

/// Loads the library from the folder of endo, and from nowhere else.
/// @return Z3, or null if it is not there.
[[nodiscard]] std::unique_ptr<ScriptRunner> loadZ3();

} // namespace endo::verifier
