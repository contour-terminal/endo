// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Ownership.hpp>
#include <frontend/check/Reports.hpp>
#include <frontend/check/SessionPart.hpp>
#include <frontend/syntax/Syntax.hpp>

/// The parts of checkRules(). Each one goes through the file on its own.
namespace endo::frontend
{

/// What a rule looks at.
struct RuleInput
{
    TypedFile const& file;         ///< The file.
    Catalogue const& catalogue;    ///< The built-in functions and types.
    ModuleExports const& imported; ///< The modules that the file imports.
    SessionPart const* part;       ///< What it is as a part of a typed line; null for a file.
    /// Who finishes which value; null only for findOwnership(), which finds that out.
    Ownership const* ownership;
};

/// @param node An expression or pattern.
/// @return The type that inference found for it, or null if it has none.
[[nodiscard]] typedtree::Type const* typeOfNode(TypedFile const& file, syntax::NodeId node);

/// @return Whether a value of a type must be closed.
///         Those that a program declares with `closed by` end without a word, see Lending.hpp.
[[nodiscard]] bool mustBeClosed(TypedFile const& file, typedtree::Type const& type);

/// Reports values that a statement gives and nobody uses. The value of a part of a typed line is used, but it
/// can be a function without its argument, or nothing that decides about the next part.
void checkUnusedValues(RuleInput const& input, Reports& reports);

/// Reports results that a `let` takes and nobody looks at.
void checkLostResults(RuleInput const& input, Reports& reports);

/// Reports a `let mut` that a function inside of its block uses.
void checkCapturedVariables(RuleInput const& input, Reports& reports);

/// Reports what may not stand where it does: `exit`, `break`, `continue` and commands.
void checkPlaces(RuleInput const& input, Reports& reports);

/// Reports a `yield` in a part of a `seq` that closes values at its end. Every other wrong place of a `yield`
/// is an error of inference.
void checkYields(RuleInput const& input, Reports& reports);

/// Reports a `let use` at the top level of a module, and values that must be closed and are bound by a plain
/// `let`, alone or inside of another value, or are in a `ref`.
void checkClosedValues(RuleInput const& input, Reports& reports);

/// Reports a value of a `let use` that is given out by the block that closes it.
void checkClosedResults(RuleInput const& input, Reports& reports);

/// Reports types that contain themselves in the argument of a function. With such a type, a program could
/// loop without a visible recursion.
void checkRecursiveTypes(RuleInput const& input, Reports& reports);

/// Reports types whose values can reach themselves through a `ref` and that are not marked with `gc`, and
/// marks that are not needed. Counting who holds a value never frees one that holds itself.
void checkCollectedTypes(RuleInput const& input, Reports& reports);

/// Reports each value parameter of a type, such as the `'n` of `Below<'n>`, that nothing around it gives.
void checkValueParameters(RuleInput const& input, Reports& reports);

/// Reports what a function on another thread cannot get, use or give: all of that is copied.
void checkThreads(RuleInput const& input, Reports& reports);

/// Refuses the words for owners and lending, which nothing checks yet.
void checkLending(RuleInput const& input, Reports& reports);
/// The function that gives, in an `ensures`, what a value was when the function was called.
inline constexpr auto OldValue = std::string_view { "old" };

/// Reports calculations with numbers alone whose result is not a number, such as `0.0 / 0.0`.
void checkConstantFloats(RuleInput const& input, Reports& reports);

/// Reports functions that a module exports without their types.
void checkExportedFunctions(RuleInput const& input, Reports& reports);

/// Warns about a computed argument of a built-in command that is known to look like an option, such as
/// `& ls ("-l")`. The command takes it for a name.
void checkOptionValues(RuleInput const& input, Reports& reports);

/// Warns about `let ls = & ls -la` at the prompt or in one of its files: it runs the command once, where an
/// alias is probably meant. Only if the name is that of the command, since otherwise nobody can tell.
void checkAliases(RuleInput const& input, Reports& reports);

/// Reports types, values, functions, parameters and properties with a name that a later version of the
/// language needs, where they are declared.
void checkReservedNames(RuleInput const& input, Reports& reports);

} // namespace endo::frontend
