// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Program.hpp
/// From the source of a strict program to something that a runtime::Session runs, and running it.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/check/Modules.hpp>
#include <runtime/Session.hpp>

namespace endo::program
{

/// A compiled program.
struct Program
{
    std::vector<codegen::CompiledModule>
        modules; ///< In the order in which they run; the program itself is last.
    std::vector<frontend::Diagnostic> warnings; ///< What looks wrong in the source.
};

/// Why there is no program.
enum class RejectionKind : uint8_t
{
    Mistake,      ///< The source has errors.
    NotSupported, ///< The source is correct as far as it is checked, but uses what cannot be compiled yet.
    Defect,       ///< The compiler made a mistake.
};

/// A source without a program.
struct Rejection
{
    RejectionKind kind {}; ///< Why.
    std::vector<frontend::Diagnostic>
        diagnostics; ///< The reasons, each with its place. Has an error at least.
};

/// Checks and compiles a source file and the modules that it imports.
/// @param path Its path as the user gave it. It decides what kind of file it is, see
///             frontend::fileKindOf(), and where modules are looked for.
/// @param source Its text.
/// @param modules Finds the modules.
/// @return The program, or why there is none.
[[nodiscard]] std::expected<Program, Rejection> compile(std::filesystem::path const& path,
                                                        std::string source,
                                                        frontend::ModuleSource& modules);

/// @param diagnostic A message.
/// @return It in one line, as `file:line:column: message`; a hint follows in brackets.
[[nodiscard]] std::string toLine(frontend::Diagnostic const& diagnostic);

/// Runs the modules of a program, up to the first one that does not complete.
/// @param session Where to run them.
/// @param program The program.
/// @return How the last one that ran ended, or why it could not be run; see runtime::Session::run().
[[nodiscard]] std::expected<runtime::Ending, std::string> run(runtime::Session& session, Program program);

/// What a process that ran a program ends with.
struct Exit
{
    int code = 0;        ///< Its exit code.
    std::string message; ///< What to tell the user, without a line break; empty if there is nothing to say.
};

/// @param ending How a program ended.
/// @param file The file of the program, for the messages about failures whose place is not known.
/// @return The exit code: 0 if it ran to its end, its own if it ended itself, 130 after Ctrl-C, and 1 in
///         every other case, which the message explains.
[[nodiscard]] Exit exitOf(runtime::Ending const& ending, std::string_view file);

} // namespace endo::program
