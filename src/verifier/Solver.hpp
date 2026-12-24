// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include <verifier/Questions.hpp>

/// @file Solver.hpp
/// Decides questions, whoever does it.
namespace endo::verifier
{

/// What the program calls a value, and what it is.
struct ExampleValue
{
    std::string name;  ///< The name, or `length xs`.
    std::string value; ///< The value as Endo writes it.
    bool operator==(ExampleValue const&) const = default;
};

/// What came out for a question.
enum class Answer : std::uint8_t
{
    Unknown,   ///< The solver has given up.
    Proven,    ///< The check never fails.
    Disproven, ///< There are values for which it fails, as far as the verifier understands the program.
};

/// An answer with its reason.
struct Verdict
{
    Answer answer {};
    std::vector<ExampleValue> example; ///< For Disproven.
    std::string reason;                ///< For Unknown.
    bool operator==(Verdict const&) const = default;
};

/// Why a solver gives no answer at all.
enum class SolverError : std::uint8_t
{
    NotFound,      ///< There is no solver.
    NotRun,        ///< It could not be run, or ended by itself.
    NotUnderstood, ///< It said something unexpected.
};

/// How long a solver tries.
struct SolverLimits
{
    std::uint64_t steps = 2'000'000; ///< The same on every machine.
    std::uint32_t seconds = 10;      ///< Only so that it ends in any case.
};

/// Decides whether checks can fail.
class Solver
{
  public:
    Solver() = default;
    Solver(Solver const&) = delete;
    Solver(Solver&&) = delete;
    Solver& operator=(Solver const&) = delete;
    Solver& operator=(Solver&&) = delete;
    virtual ~Solver() = default;

    /// @return Its name and version, which belong to every result that is kept.
    [[nodiscard]] virtual std::string identity() const = 0;

    /// @param terms Those of the question.
    /// @param question A question with a claim.
    [[nodiscard]] virtual std::expected<Verdict, SolverError> decide(Terms const& terms,
                                                                     Question const& question) = 0;
};

} // namespace endo::verifier
