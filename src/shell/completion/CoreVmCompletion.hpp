// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file CoreVmCompletion.hpp
/// @brief Completion for the language that CoreVM runs. Goes with CoreVM.

#include <shell/completion/Completer.hpp>

#include <endo-language/codegen/IRGenerator.hpp>

#include <core/platform/FileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <memory>

namespace endo
{

/// @brief Makes the completer of the prompt for this language, whose names and properties it adds.
/// @param env The environment.
/// @param workingDirectory The working directory.
/// @param history The earlier lines.
/// @param state The names that earlier commands have defined; must outlive the result, as the others.
/// @param fs The file system.
/// @return The completer.
[[nodiscard]] std::unique_ptr<Completer> createCoreVmCompleter(
    core::platform::ProcessEnvironment const& env,
    core::platform::WorkingDirectory const& workingDirectory,
    History const& history,
    FSharpPersistentState const& state,
    core::platform::FileSystem const& fs);

} // namespace endo
