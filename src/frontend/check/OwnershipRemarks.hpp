// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/catalogue/OwnedKinds.hpp>
#include <frontend/catalogue/ResultSources.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Scheme.hpp>

/// @file OwnershipRemarks.hpp
/// Says beside a type what it cannot: who has to close the values that go in and come out. The signatures of
/// modules and the hover of the editor have the same lines.

namespace endo::frontend
{

/// The value belongs to whoever gets it.
inline constexpr auto GivesNewValue = std::string_view { "gives a new value: whoever calls it closes it" };

/// Nobody can be sure whose the value is, see ResultSources::isUnsure.
inline constexpr auto UnknownOwner = std::string_view { "who closes the result is not known" };

/// Of a property with a `set`.
inline constexpr auto KeepsAssigned = std::string_view { "may keep what is assigned to it" };

/// A name with a type, and what is known about its owners.
struct OwnedName
{
    Scheme const& type;                         ///< Its type.
    ResultSources const& sources;               ///< For a function what it does; for a property its `get`.
    ValueKind kind {};                          ///< Whether it is a property.
    std::span<std::string const> parameters {}; ///< The names of its parameters, as far as they have one.
};

/// @param name A name.
/// @param file The file that the type comes from or that uses it.
/// @param imported The modules that this file imports.
/// @param kinds The kinds of values that have to be closed.
/// @return One line for each parameter that a function may keep, or of which nobody knows, or that it gives
///         to another parameter, which may keep it; and one about its result if that is not known to belong
///         to a name. Only what can hold a value of a kind counts, and of parameters also code, which can use
///         one. A type variable can stand for each of these, but one in the result that is in a parameter too
///         tells itself where the value comes from. A value that is no function has no lines.
[[nodiscard]] std::vector<std::string> ownershipRemarks(OwnedName const& name,
                                                        TypedFile const& file,
                                                        ModuleExports const& imported,
                                                        OwnedKinds const& kinds);

} // namespace endo::frontend
