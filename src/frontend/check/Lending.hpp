// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <frontend/check/RuleParts.hpp>

/// @file Lending.hpp
/// Checks what the words `own` and `mut` promise, by the design of ownership and threads, "Level 2".
///
/// A value of an `own type` has one owner. Who gets it with `own` is the new one, and the old name is gone.
/// All others only look at it for the time of a call, or change it with `mut`; they cannot keep it. Each
/// function is looked at once, and knows of others only their types.
namespace endo::frontend
{

/// Reports each use of a value that is gone, kept by somebody who only borrows it, or changed while somebody
/// else uses it.
/// @param input The file. It has no errors in its types.
/// @param reports Receives the errors.
void findLendingMistakes(RuleInput const& input, Reports& reports);

} // namespace endo::frontend
