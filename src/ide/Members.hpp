// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Analysis.hpp>
#include <frontend/check/Scheme.hpp>

/// What a name can be followed or completed by, from the types of a source.
namespace endo::ide
{

/// What a member is.
enum class MemberKind : uint8_t
{
    Value,    ///< A value.
    Function, ///< A function.
    Property, ///< A property.
    Type,     ///< A type.
    Case,     ///< A case of a union.
    Field,    ///< A field of a record, or a part of a value of the language.
    Module,   ///< A module.
};

/// Something behind a dot.
struct Member
{
    std::string name;                     ///< Its name.
    MemberKind kind {};                   ///< What it is.
    std::optional<frontend::Scheme> type; ///< Its type; nothing if it is not known.
    std::string builtin;                  ///< Its name in the catalogue, if it is a built-in function.
};

/// Tells whether a function takes a value, without regard to the limits of its type variables.
/// @param parameter The type of a parameter; each of its variables stands for any type.
/// @param value A type; a variable in it stands for itself.
/// @return Whether a value of this type fits.
[[nodiscard]] bool fits(frontend::Scheme const& parameter, frontend::Scheme const& value);

/// @param function The type of a function.
/// @return The types of its parameters, in order; none for a value.
[[nodiscard]] std::vector<frontend::Scheme> parametersOf(frontend::Scheme const& function);

/// @param analysis A source.
/// @param type The type of a value in it.
/// @return What can stand behind the value and a dot: the fields, and the functions that take the value.
[[nodiscard]] std::vector<Member> membersOfValue(frontend::Analysis const& analysis,
                                                 frontend::Catalogue const& catalogue,
                                                 frontend::Scheme const& type);

/// @param analysis A source.
/// @param path A module or union as it can be written in the source, as `Tools` or `Shape`.
/// @param around The inline modules around the place where it is written, as `Outer.Inner`; empty at the top.
/// @return Its public functions, values, types, cases and inline modules; none if there is no such module.
[[nodiscard]] std::vector<Member> membersOfModule(frontend::Analysis const& analysis,
                                                  frontend::Catalogue const& catalogue,
                                                  std::string_view path,
                                                  std::string_view around);

/// @return The inline modules around a place, as `Outer.Inner`; empty if there are none.
[[nodiscard]] std::string modulesAround(frontend::Analysis const& analysis,
                                        frontend::SourcePosition position);

} // namespace endo::ide
