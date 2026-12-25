// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Syntax.hpp>

/// Files that describe functions and types of the runtime, such as src/runtime/library/Natives.endoi.
namespace endo::frontend::syntax
{

/// Whose the values are that are in the result of a function.
enum class NativeGives : uint8_t
{
    Unsure, ///< Nobody knows.
    New,    ///< `gives new`: nothing else has them.
    On,     ///< `gives on`: those of its arguments, each exactly once.
};

/// Whether a function still has something of its arguments when it has returned.
enum class NativeKeeps : uint8_t
{
    Nothing,   ///< `keeps nothing`
    Arguments, ///< `keeps`
};

/// Where a function runs the functions that it takes.
enum class RunsOn : uint8_t
{
    ThisThread,   ///< Where it was called.
    OtherThreads, ///< `crosses`: on other threads, too.
};

/// `val private name<'a: limit> : type marks kind, kind gives new keeps`
struct NativeValue
{
    SourceRange range;                     ///< Where it stands.
    Identifier name;                       ///< The name, with its module.
    std::vector<TypeParameter> parameters; ///< The type variables that are limited, with the limit as type.
    TypePtr type;                          ///< The type; a FunctionType for a function.
    std::vector<Identifier> marks;         ///< The kinds of marks that a call has.
    NativeGives gives {};                  ///< What must be closed in its result.
    std::optional<NativeKeeps> keeps;      ///< With `keeps` or `keeps nothing`.
    RunsOn runsOn {};                      ///< With `crosses`, on other threads.
    Visibility visibility {};              ///< With `private`, programs cannot use it.
};

/// `type Name closed by function`
struct ClosedType
{
    SourceRange range;   ///< Where it stands.
    Identifier name;     ///< The name.
    Identifier closedBy; ///< The function that closes a value, with its module.
};

/// `own type Name<'a>`, also with `closed by function`
struct HiddenType
{
    bool isOwned = true;                   ///< With `own`, not `shared`: whether each value has one owner.
    SourceRange range;                     ///< Where it stands.
    Identifier name;                       ///< The name.
    std::vector<TypeParameter> parameters; ///< Its parameters.
    std::optional<Identifier> closedBy;    ///< The function that closes a value, with its module.
};

/// A parsed file of this kind.
struct NativesFile
{
    std::vector<NativeValue> values;     ///< The functions and values.
    std::vector<ClosedType> closedTypes; ///< The types without visible parts whose values must be closed.
    std::vector<HiddenType> hiddenTypes; ///< The other types without visible parts. Each value has one owner.
    std::vector<StmtPtr> types;          ///< The other types; each holds a TypeDecl, or an ErrorStmt.
};

/// Reads such a file.
/// @param source The text of the file.
/// @param fileName Its name.
/// @param diagnostics Receives the errors.
/// @return What could be read; complete if no error was reported.
[[nodiscard]] NativesFile parseNatives(std::string source, std::string fileName, Diagnostics& diagnostics);

} // namespace endo::frontend::syntax
