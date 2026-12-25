// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <expected>
#include <memory>
#include <string>
#include <utility>

#include <verifier/KeptProofs.hpp>

using namespace endo::verifier;
using core::platform::testing::InMemoryFileSystem;

namespace
{

/// Gives the same verdict for every question, and counts them.
class CountingSolver final: public Solver
{
  public:
    CountingSolver(Answer answer, int& questions): _answer { answer }, _questions { questions } {}

    [[nodiscard]] std::string identity() const override { return "counting"; }

    [[nodiscard]] std::expected<Verdict, SolverError> decide(Terms const& /*terms*/,
                                                             Question const& /*question*/) override
    {
        ++_questions;
        return Verdict { .answer = _answer, .example = {}, .reason = {} };
    }

  private:
    Answer _answer;
    int& _questions;
};

/// Who asks, as a new start of endo with the same files.
struct Start
{
    InMemoryFileSystem const& files;
    std::string identity = "Z3";
    Answer answer = Answer::Proven;

    /// @param claim What the question claims.
    /// @return The answer, and whether the solver was asked.
    [[nodiscard]] std::pair<Answer, bool> ask(bool claim, QuestionKind kind = QuestionKind::Check) const
    {
        auto questions = 0;
        auto solver = KeptProofs { [&] { return std::make_unique<CountingSolver>(answer, questions); },
                                   identity,
                                   std::make_unique<ProofFile>(files, "/cache/endo/proofs/a.proofs") };
        auto terms = Terms {};
        auto question = Question {};
        question.kind = kind;
        question.path = terms.truth(true);
        question.claim = terms.truth(claim);
        auto const verdict = solver.decide(terms, question);
        REQUIRE(verdict.has_value());
        return { verdict->answer, questions > 0 };
    }
};

using Outcome = std::pair<Answer, bool>;

} // namespace

TEST_CASE("verifier.kept.what_was_shown_is_not_asked_again")
{
    auto const files = InMemoryFileSystem {};
    auto const start = Start { .files = files };
    CHECK(start.ask(true) == Outcome { Answer::Proven, true });
    CHECK(start.ask(true) == Outcome { Answer::Proven, false });
    // Another question, another solver, and the same text with another meaning
    CHECK(start.ask(false).second);
    CHECK(Start { .files = files, .identity = "another Z3" }.ask(true).second);
    CHECK(Start { .files = files, .answer = Answer::Disproven }.ask(true, QuestionKind::Contradiction)
          == Outcome { Answer::Disproven, true });
    CHECK(start.ask(true, QuestionKind::Contradiction) == Outcome { Answer::Disproven, false });
}

TEST_CASE("verifier.kept.what_was_not_shown_is_asked_again")
{
    auto const files = InMemoryFileSystem {};
    for (auto const answer: { Answer::Unknown, Answer::Disproven, Answer::Disproven })
        CHECK(Start { .files = files, .answer = answer }.ask(true) == Outcome { answer, true });
    // That something contradicts itself is a mistake, and its message comes from the solver.
    for (auto const answer: { Answer::Unknown, Answer::Proven, Answer::Proven })
        CHECK(Start { .files = files, .answer = answer }.ask(true, QuestionKind::Contradiction)
              == Outcome { answer, true });
}

TEST_CASE("verifier.kept.a_damaged_file_only_costs_time")
{
    auto files = InMemoryFileSystem {};
    auto const start = Start { .files = files };
    CHECK(start.ask(true).second);
    auto const file = std::string { "/cache/endo/proofs/a.proofs" };
    auto const whole = files.readFile(file).value_or("");
    REQUIRE(whole.size() > 64);
    REQUIRE(files.writeFile(file, whole.substr(0, whole.size() / 2)).has_value());
    CHECK(start.ask(true) == Outcome { Answer::Proven, true });
    CHECK(start.ask(true) == Outcome { Answer::Proven, false });
}

TEST_CASE("verifier.kept.a_solver_that_is_missing_is_an_error")
{
    auto const files = InMemoryFileSystem {};
    auto solver = KeptProofs { [] { return std::unexpected { SolverError::NotFound }; },
                               "Z3",
                               std::make_unique<ProofFile>(files, "/a.proofs") };
    auto terms = Terms {};
    auto question = Question {};
    question.path = terms.truth(true);
    question.claim = terms.truth(true);
    CHECK(solver.decide(terms, question) == std::unexpected { SolverError::NotFound });
}
