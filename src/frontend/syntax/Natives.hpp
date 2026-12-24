// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Syntax.hpp>

/// Files that describe functions and types of the runtime, such as src/runtime/library/Natives.endoi.
namespace endo::frontend::syntax
{

/// `val private name<'a: limit> : type marks kind, kind`
struct NativeValue
{
    SourceRange range;                     ///< Where it stands.
    Identifier name;                       ///< The name, with its module.
    std::vector<TypeParameter> parameters; ///< The type variables that are limited, with the limit as type.
    TypePtr type;                          ///< The type; a FunctionType for a function.
    std::vector<Identifier> marks;         ///< The kinds of marks that a call has.
    bool givesNew = false;                 ///< With `gives new`: what must be closed in its result is new.
    Visibility visibility {};              ///< With `private`, programs cannot use it.
};

/// `type Name closed by function`
struct ClosedType
{
    SourceRange range;   ///< Where it stands.
    Identifier name;     ///< The name.
    Identifier closedBy; ///< The function that closes a value, with its module.
};

/// A parsed file of this kind.
struct NativesFile
{
    std::vector<NativeValue> values;     ///< The functions and values.
    std::vector<ClosedType> closedTypes; ///< The types without visible parts.
    std::vector<StmtPtr> types;          ///< The other types; each holds a TypeDecl, or an ErrorStmt.
};

/// Reads such a file.
/// @param source The text of the file.
/// @param fileName Its name.
/// @param diagnostics Receives the errors.
/// @return What could be read; complete if no error was reported.
[[nodiscard]] NativesFile parseNatives(std::string source, std::string fileName, Diagnostics& diagnostics);

} // namespace endo::frontend::syntax
