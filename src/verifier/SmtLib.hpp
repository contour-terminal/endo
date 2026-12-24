// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <string>
#include <string_view>

#include <verifier/Solver.hpp>

/// @file SmtLib.hpp
/// Questions and answers in SMT-LIB 2, which many solvers read and write.
namespace endo::verifier
{

/// @param question A question with a claim.
/// @return A script that asks for values with which the program gets there and the claim is false.
[[nodiscard]] std::string toSmtLib(Terms const& terms, Question const& question, SolverLimits const& limits);

/// @param output What a solver has written for the script of the same question.
[[nodiscard]] std::expected<Verdict, SolverError> readAnswer(Terms const& terms,
                                                             Question const& question,
                                                             std::string_view output);

} // namespace endo::verifier
