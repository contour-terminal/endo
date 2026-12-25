// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>

#include <frontend/check/ModuleCheck.hpp>
#include <typedtree/Tree.hpp>
#include <verifier/Questions.hpp>
#include <verifier/Solver.hpp>

/// @file Proving.hpp
/// Says in errors with a place what is not proven about a program. `endo check --prove` shows them, and a
/// program that needs a proof does not start with one.
namespace endo::proving
{

/// Gives a solver, or says why it cannot be asked.
using SolverFactory =
    std::function<std::expected<std::unique_ptr<verifier::Solver>, verifier::SolverError>()>;

/// What a program has to be proven for before it runs.
enum class ProofDemand : std::uint8_t
{
    WhereAsked,   ///< Its files with the line `requires proof`, and all modules that these need.
    UnlessWaived, ///< The same, and all other files but those with the line `without proof`.
    WholeProgram, ///< All of its files.
};

/// What becomes of the checks in a running program that are proven not to fail.
enum class ProvenChecks : std::uint8_t
{
    Kept,    ///< The program computes them all the same: a mistake of the prover ends it, and does nothing
             ///< worse.
    Omitted, ///< The program leaves them out, and is faster.
};

/// What the user asks for about the proofs of a program.
struct ProofChoice
{
    ProofDemand demand = ProofDemand::WhereAsked; ///< What has to be proven before it runs.
    ProvenChecks checks = ProvenChecks::Kept;     ///< What becomes of the checks that are.
};

/// Whether something may rest on what nobody has proven.
enum class Assumptions : std::uint8_t
{
    Allowed, ///< An `assume` and a condition that is only read are no errors.
    Refused, ///< They are.
};

/// What came out for a file.
struct ProofCounts
{
    std::size_t proven = 0;      ///< How many places cannot fail.
    std::size_t assumed = 0;     ///< How many are an `assume` without a proof.
    typedtree::ProofTable table; ///< What the code generator may count on, see verifier::tableOf().
};

/// Proves what a file needs, and adds an error to its diagnostics for each place without a proof.
/// @param file The file. What is proven to end no longer waits for a proof, nor does what has an error now.
/// @param modules The modules that it imports, see verifier::questionsAbout().
/// @param solver Who is asked.
/// @param assumptions Whether an `assume` without a proof is an error.
/// @return How many places are proven, or why the solver gave no answer.
[[nodiscard]] std::expected<ProofCounts, verifier::SolverError> addProofErrors(
    frontend::CheckResult& file,
    verifier::Modules const& modules,
    verifier::Solver& solver,
    Assumptions assumptions);

/// What decides whether a file needs a proof.
struct ProgramFile
{
    std::set<std::string> modules; ///< As which modules others import it, see CheckResult::module.
    std::optional<frontend::syntax::ProofLine> proof; ///< What it says about its proof.
    std::shared_ptr<typedtree::Tree const> tree;      ///< Says what it imports; null if it cannot run anyway.
};

/// @param files The files of one or several programs, in any order.
/// @param demand What the user asks for.
/// @return For each of them whether it has to be proven before the program runs.
[[nodiscard]] std::vector<bool> needProof(std::span<ProgramFile const> files, ProofDemand demand);

} // namespace endo::proving
