// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <frontend/check/Ownership.hpp>
#include <frontend/check/RuleParts.hpp>

/// @file Lending.hpp
/// Checks what the words `own` and `mut` promise, by the design of ownership and threads, "Level 2".
///
/// A value of an `own type` has one owner. Who gets it with `own` is the new one, and the old name is gone.
/// All others only look at it for the time of a call, or change it with `mut`; they cannot keep it. Each
/// function is looked at once, and knows of others only their types.
namespace endo::frontend
{

/// @return Whether a file or one of its modules has a word that findLendingMistakes() is about. Without one,
/// there is
///         nothing to find.
[[nodiscard]] bool mentionsLending(RuleInput const& input);

/// Reports each use of a value that is gone, kept by somebody who only borrows it, or changed while somebody
/// else uses it.
/// @param input The file. It has no errors in its types.
/// @param reports Receives the errors.
/// @return Which names finish their value at their end: those of a type that the program declares with
/// `closed by`,
///         and parameters with `own`.
OwnerEnds findLendingMistakes(RuleInput const& input, Reports& reports);

} // namespace endo::frontend
