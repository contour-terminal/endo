// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/CommandPlaces.hpp>
#include <frontend/check/FileEffects.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/Scheme.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Types.hpp>

namespace endo::frontend
{

struct Ownership;

/// How the message about a type begins that nothing in the file decides.
inline constexpr auto UnknownTypeMessage = std::string_view { "the type of this is not known" };

/// The type variables of a generic function or value.
struct Generics
{
    /// The number of each one, as in typedtree::TypeVariable, in the order of their first use in the type. At
    /// the top level these are 0, 1 and so on. The variables of a function inside of another one get the
    /// numbers behind those, so no number has two meanings in one definition of the top level.
    std::vector<uint32_t> variables;
    /// The limits of each one, in the order of TypeLimit; one that another implies is left out.
    std::vector<std::vector<TypeLimit>> limits;
};

/// A file with the types of its parts.
///
/// A part with an error, or one whose type is not known because of an error elsewhere, has no type here.
/// Without errors, every expression and pattern has one, except in conditions: those of clauses, `assert`,
/// `assume` and `where`. They are not looked at yet, since the integers in them follow rules of their own.
struct TypedFile
{
    ResolvedFile resolved;      ///< The file.
    typedtree::TypeTable types; ///< Has all types that are named below.
    /// The type of every expression and pattern. A TypeVariable in it is one of the definition at the top
    /// level around it, see Generics.
    std::unordered_map<syntax::NodeId, typedtree::TypeId> typeOf;
    /// The expressions and patterns whose values are of a type with a condition, such as `Port`, with its
    /// name. Not for one with arguments. `typeOf` only has the type that it is made of.
    std::unordered_map<syntax::NodeId, TypeName> conditions;
    /// For every use of something generic, at the node that has its target: what each variable stands for.
    std::unordered_map<syntax::NodeId, std::vector<typedtree::TypeId>> typeArguments;
    /// For every expression whose type is a function that takes or changes an argument: what it does with
    /// each, up to the last one of those.
    std::unordered_map<syntax::NodeId, std::vector<typedtree::Passing>> passing;
    /// The variables of each generic function or value, at the NamePattern that defines it.
    std::unordered_map<syntax::NodeId, Generics> generics;
    /// The fields that stand for a function, such as `xs.length`, at the node of the Field.
    std::unordered_map<syntax::NodeId, MemberUse> members;
    /// Where each command stands, at the node of the CommandExpr. A Statement has the type unit, but what
    /// runs is a result<unit, Error> whose `Error` leaves the function, `try` or file.
    std::unordered_map<syntax::NodeId, CommandPlace> commands;
    /// What the types that the file declares are made of, by their names; `Inner.T` for one of an inline
    /// module. A type whose declaration has an error can be missing.
    std::map<std::string, TypeParts, std::less<>> declared;
    /// The types of what other files can use, by the names in ResolvedFile::bindings. A name is not there if
    /// its definition has an error.
    std::unordered_map<std::string, Scheme> exports;
    /// Its effects. Nothing if they have not been looked for, as after an error: then they are not known, and
    /// may be any.
    std::optional<EffectsOfFile> effects;
    Endings endings; ///< What repeats in it. Empty without `effects`.
    /// The types whose values somebody has to finish: those of the catalogue, of the file and of its modules.
    OwnedKinds ownedKinds;
};

/// @param file A file with its types.
/// @param name Its name, see ImportedModule::name.
/// @param imported The modules that it imports.
/// @param ownership Who finishes which value in it. Without it, others cannot be sure whose the values are
///                  that its functions give.
/// @return What other files can know about it.
[[nodiscard]] ModuleInterface interfaceOf(TypedFile const& file,
                                          std::string name,
                                          ModuleExports const& imported,
                                          Ownership const* ownership = nullptr);

/// Finds out the types in a file, and reports what does not fit.
/// @param file The file.
/// @param catalogue The built-in functions and types.
/// @param imported The modules that the file imports.
/// @param diagnostics Receives the errors, in the order of their places.
/// @param shown Of the types of earlier commands, those in scope: only they are found by the names of their
///              fields. Null for a file, which sees none of them. If they are there and the file has no name,
///              it is a part of a typed line, and a bare value can have an open type, as `None` and `[]` do.
/// @return The file with its types.
[[nodiscard]] TypedFile infer(ResolvedFile file,
                              Catalogue const& catalogue,
                              ModuleExports const& imported,
                              Diagnostics& diagnostics,
                              std::set<TypeName> const* shown = nullptr);

} // namespace endo::frontend
