// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <memory>
#include <optional>

#include <verifier/ScriptRunner.hpp>

/// @file Z3Library.hpp
/// Z3, which comes with endo. It is loaded only by who asks it, since it is large.
namespace endo::verifier
{

/// Loads the library from the folder of endo, and from nowhere else.
/// @return Z3, or null if it is not there.
[[nodiscard]] std::unique_ptr<ScriptRunner> loadZ3();

/// @return The file that has the code of Z3: the library, or this program if Z3 is a part of it. Nothing if
/// that is
///         not known.
[[nodiscard]] std::optional<std::filesystem::path> z3File();

} // namespace endo::verifier
