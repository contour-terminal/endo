// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file Program.hpp
/// From the source of a strict program to something that a runtime::Session runs, and running it.

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <codegen/Compiler.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/check/EffectRules.hpp>
#include <frontend/check/Modules.hpp>
#include <program/Library.hpp>
#include <proving/Proving.hpp>
#include <runtime/Session.hpp>

namespace endo::program
{

/// A compiled program.
struct Program
{
    /// The modules of the library that it uses, each behind those it uses itself.
    std::vector<LibraryModule> library;
    std::vector<codegen::CompiledModule>
        modules; ///< In the order in which they run; the program itself is last.
    std::vector<frontend::Diagnostic> warnings; ///< What looks wrong in the source.
};

/// Why there is no program.
enum class RejectionKind : uint8_t
{
    Mistake,      ///< The source has errors.
    NotSupported, ///< The source is correct as far as it is checked, but uses what cannot be compiled yet.
    NotProven,    ///< It needs a proof, see ProofRequest, and has none.
    Defect,       ///< The compiler made a mistake.
};

/// Which proofs a program needs before it runs.
struct ProofRequest
{
    /// For which files, and what becomes of their checks. A file with the line `requires proof` always needs
    /// one.
    proving::ProofChoice choice;
    /// Gives the solver, and is only called if something needs a proof. Without one, nothing is proven.
    proving::SolverFactory solver;
};

/// A source without a program.
struct Rejection
{
    RejectionKind kind {}; ///< Why.
    std::vector<frontend::Diagnostic>
        diagnostics; ///< The reasons, each with its place. Has an error at least.
    /// For NotProven: whether it could run without that proof, since no file asks for it itself.
    bool isWaivable = false;
};

/// The library, compiled for the memory that a program is to use.
struct Libraries
{
    /// @param one The only one that a program can use.
    Libraries(LibraryModules& one) noexcept: preferred { &one } {}

    /// @param first The one to use if possible.
    /// @param second The one for programs that need something that the first memory does not have yet, or
    /// whose values can
    ///               reach themselves.
    Libraries(LibraryModules& first, LibraryModules& second) noexcept:
        preferred { &first }, otherwise { &second }
    {
    }

    LibraryModules* preferred;
    LibraryModules* otherwise = nullptr;
};

/// Checks and compiles a source file and the modules that it imports.
/// @param path Its path as the user gave it. It decides what kind of file it is, see
///             frontend::fileKindOf(), and where modules are looked for.
/// @param source Its text.
/// @param modules Finds the modules.
/// @param libraries Has the modules of the library, and says where the values are kept. It is only asked for
/// the
///                  modules that the program uses.
/// @param effects Whether effects and endings are checked.
/// @param interrupts Where the program looks for Ctrl-C.
/// @param proofs What has to be proven. What is not is a mistake, and then there is no program.
/// @param interrupts Where the program asks for Ctrl-C. The library always does so only in long runs.
/// @param end When variables let go of counted values.
/// @return The program, or why there is none.
[[nodiscard]] std::expected<Program, Rejection> compile(
    std::filesystem::path const& path,
    std::string source,
    frontend::ModuleSource& modules,
    Libraries libraries,
    frontend::EffectChecks effects = frontend::DefaultEffectChecks,
    codegen::InterruptChecks interrupts = codegen::InterruptChecks::InLongRuns,
    ProofRequest const& proofs = {},
    codegen::ValueEnd end = codegen::ValueEnd::WithLastUse);

/// Makes a program of compiled modules.
/// @param modules The modules in the order in which they run.
/// @param library Has the modules of the library. It is only asked for those that these modules use.
/// @return The program; or why a module of the library is missing, which is a defect of endo.
[[nodiscard]] std::expected<Program, std::string> link(std::vector<codegen::CompiledModule> modules,
                                                       LibraryModules& library);

/// Finds the modules of the library that compiled modules use.
/// @param modules The modules.
/// @param library Has the modules of the library.
/// @return Those that they use, each behind those it uses itself; or why one is missing, which is a defect of
///         endo.
[[nodiscard]] std::expected<std::vector<LibraryModule>, std::string> libraryOf(
    std::span<codegen::CompiledModule const> modules, LibraryModules& library);

/// @param diagnostic A message.
/// @return It in one line, as `file:line:column: message`, with `warning: ` or `note: ` in front of the
/// message
///         if it is one; a hint follows in brackets.
[[nodiscard]] std::string toLine(frontend::Diagnostic const& diagnostic);

/// Runs the modules of a program, up to the first one that does not complete. Modules of the library that the
/// session has already do not run again.
/// @param session Where to run them.
/// @param program The program.
/// @return How the last one that ran ended, or why it could not be run; see runtime::Session::run().
[[nodiscard]] std::expected<runtime::Ending, std::string> run(runtime::Session& session, Program program);

/// Makes a session without modules for another thread, see System::createThreadSession().
using MakeThreadSession = std::function<std::expected<runtime::ThreadSession, std::string>(runtime::Host&)>;

/// The same, but what the program does with `Thread` runs on several threads.
/// @param session Where to run them.
/// @param program The program.
/// @param makeSession Makes a session for each thread. Any thread calls it, as long as @p session lives.
/// @return See above.
[[nodiscard]] std::expected<runtime::Ending, std::string> run(runtime::Session& session,
                                                              Program program,
                                                              MakeThreadSession makeSession);

/// What a process that ran a program ends with.
struct Exit
{
    int code = 0;        ///< Its exit code.
    std::string message; ///< What to tell the user, without a line break; empty if there is nothing to say.
};

/// @param ending How a program ended.
/// @param file The file of the program, for the messages about failures whose place is not known.
/// @return The exit code: 0 if it ran to its end, its own if it ended itself, 130 after Ctrl-C, 141 if
///         it was stopped because nobody reads its output any more, and 1 in every other case, which the
///         message explains.
[[nodiscard]] Exit exitOf(runtime::Ending const& ending, std::string_view file);

} // namespace endo::program
