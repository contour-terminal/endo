// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <typedtree/Tree.hpp>

/// What a debugger needs to show the variables of a program that has stopped.
namespace endo::codegen
{

/// How a function came to a variable.
enum class VariableKind : uint8_t
{
    Local,     ///< Bound in the function: with `let`, by a loop or by a pattern.
    Parameter, ///< One of its parameters.
    Captured,  ///< One of the function around it. Unless it can be assigned to, this is a copy.
};

/// A WebAssembly local that holds the value.
struct InLocal
{
    uint32_t local = 0; ///< Its index within the function.
    auto operator<=>(InLocal const&) const = default;
};

/// A field that holds the value, of an object that lives as long as the traversal of a `seq`.
struct InFrame
{
    uint32_t local = 0; ///< The index of the local that holds the object.
    uint32_t field = 0; ///< The field.
    auto operator<=>(InFrame const&) const = default;
};

/// Where a value is. A `unit` is nowhere: it has only one value.
using VariablePlace = std::variant<std::monostate, InLocal, InFrame>;

/// A variable of the source in one function of the module.
struct DebugVariable
{
    uint32_t function = 0;     ///< The index of the function.
    std::string name;          ///< Its name.
    VariableKind kind {};      ///< How the function came to it.
    VariablePlace place;       ///< Where the value is. Before the variable has one, that is 0 or null.
    typedtree::TypeId type {}; ///< Its type, one of DebugTables::types.
    /// As Representation::runtimeType: tells what a number means. Empty for a value of a type variable.
    std::string runtimeType;
    /// If values are counted: the indices of the locals that hold the descriptions of the types which the
    /// type variables of the function stand for, see TypeDescriptions.hpp.
    std::vector<uint32_t> descriptions;
    /// Where the name can be used, from behind its definition on. Inside, another variable of that name can
    /// hide it, see visibleAt().
    typedtree::SourceRange visible;
};

/// A place in the source, which counts from 1.
struct SourcePlace
{
    uint32_t line = 0;   ///< The line.
    uint32_t column = 0; ///< The column.
    auto operator<=>(SourcePlace const&) const = default;
};

/// A top-level value.
struct DebugValue
{
    std::string name;               ///< Its name.
    std::optional<uint32_t> global; ///< The index of the global that holds it; nothing for a `unit`.
    typedtree::TypeId type {};      ///< Its type, one of DebugTables::types.
    std::string runtimeType;        ///< As DebugVariable::runtimeType.
    /// Where the top-level statements stand once it has its value. Before, it is 0 or null.
    SourcePlace setAt;
    bool isMutable = false; ///< Whether the program can assign to it.
};

/// The fields of a record or of a case.
struct DebugFields
{
    std::string caseName; ///< The name of the case; empty for a record.
    /// Their types. `(var n)` in there is the `n`-th argument of the type.
    std::vector<typedtree::TypeId> types;
    std::vector<std::string> names; ///< Their names, one for each; empty for a field without one.
};

/// The variables of a module. What the compiler has invented is left out.
struct DebugTables
{
    typedtree::TypeTable types;           ///< What the types refer to.
    std::vector<DebugVariable> variables; ///< By function, in the order in which they are bound.
    std::vector<DebugValue> values;       ///< The top-level values, in the order of the source.
    uint32_t main = 0;                    ///< The index of the function with the top-level statements.
    bool isCounted = false;               ///< Whether the values are in linear memory, see ValueMemory.
    /// The records and unions that the module knows, by their modules and names.
    std::map<std::pair<std::string, std::string>, std::vector<DebugFields>> declared;
};

/// Finds the variables that a name can mean at a place.
/// @param tables The tables of a module.
/// @param function The index of the function that has stopped.
/// @param place Where it has.
/// @return The variables in the order in which they are bound; of those with the same name only the
///         innermost. Valid as long as @p tables.
[[nodiscard]] std::vector<DebugVariable const*> visibleAt(DebugTables const& tables,
                                                          uint32_t function,
                                                          SourcePlace place);

} // namespace endo::codegen
