// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "CheckFixes.hpp"
#include <frontend/check/Checker.hpp>

/// @file CheckSignatures.hpp
/// The files with the signatures of modules, for `endo check --signatures`.

namespace endo::check
{

/// The signatures of a module.
struct ModuleSignatures
{
    std::filesystem::path path; ///< The `.endoi` beside the module.
    std::string text;           ///< What it has to contain.
};

/// A file that could not be written.
struct SignatureFailure
{
    std::filesystem::path path; ///< The file.
    std::string message;        ///< Why, for people.
};

/// What came out for all files.
struct SignatureOutcome
{
    std::vector<std::filesystem::path> written; ///< Those that are new or have another text now.
    std::vector<SignatureFailure> failures;     ///< Those that should have been written.
};

/// @param module The path of a module.
/// @return The path of the file with its signatures.
[[nodiscard]] std::filesystem::path signatureFileOf(std::filesystem::path const& module);

/// Finds out what a module offers.
/// @param checker Checks it, and has to check effects too.
/// @param module The module.
/// @return Its signatures; nothing if it or a module that it needs has an error.
[[nodiscard]] std::optional<ModuleSignatures> signaturesFor(frontend::Checker& checker,
                                                            InputFile const& module);

/// Writes files with signatures. One that has the right text is not touched, and neither is one that
/// something else than `endo check --signatures` has written.
/// @param fs Where the files are.
/// @param signatures What to write.
/// @return What was written, and what was not.
[[nodiscard]] SignatureOutcome writeSignatures(core::platform::FileSystem const& fs,
                                               std::span<ModuleSignatures const> signatures);

/// @param fs Where the files are.
/// @param checker See signaturesFor().
/// @param module A module.
/// @return Whether `endo check --signatures` has written a file for it that has another text than it would
/// write
///         now. Without such a file, and if the module has an error, it is not out of date.
[[nodiscard]] bool isOutOfDate(core::platform::FileSystem const& fs,
                               frontend::Checker& checker,
                               InputFile const& module);

} // namespace endo::check
