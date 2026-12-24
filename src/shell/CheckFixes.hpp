// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include <frontend/check/Modules.hpp>

/// @file CheckFixes.hpp
/// Writes the corrections that the checker is sure of into the files, for `endo check --fix`.

namespace endo::check
{

/// A file that was asked for.
struct InputFile
{
    std::filesystem::path path; ///< Its path as the user gave it, or below the folder that was given.
    std::string source;         ///< Its text.
};

/// Why a file has not got its corrections.
enum class FixFailureKind : uint8_t
{
    NotCorrected, ///< The corrections would not do. The file has not been touched.
    NotWritten,   ///< It cannot be written. It has the content that it had.
};

/// A file that has not got its corrections.
struct FixFailure
{
    FixFailureKind kind {};     ///< Why, for the exit status.
    std::filesystem::path path; ///< The file as the user gave it.
    std::string message;        ///< Why, for people.
};

/// What came out for all files.
struct FixOutcome
{
    std::vector<std::filesystem::path> corrected; ///< The files that were written, modules first.
    std::vector<FixFailure> failures;             ///< Those that should have been.
};

/// Corrects files by what their diagnostics propose, until nothing is left to correct, and writes those that
/// have changed. Nothing is written before all corrections are known.
///
/// A file is written only if its new text can be parsed, has only errors that the
/// old one has at the same places, has a tree if the old one had one, and has lost no comment; and if nobody
/// has changed it in the meantime. Any other stays as it is, and then the files that import it are corrected
/// for its old text.
/// @param fs Where the files are.
/// @param modules Finds the modules. Those that are not among the files are not changed.
/// @param files The files that were asked for. One that is there twice counts once.
/// @return What was written, and what was not.
[[nodiscard]] FixOutcome fixFiles(core::platform::FileSystem const& fs,
                                  frontend::ModuleSource& modules,
                                  std::span<InputFile const> files);

} // namespace endo::check
