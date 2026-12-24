// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <verifier/DirectSolver.hpp>
#include <verifier/TestSolver.hpp>
#include <verifier/WorkerSolver.hpp>
#include <verifier/Z3Library.hpp>

using namespace endo::verifier;

namespace
{

/// A question with a claim that is right.
struct Asked
{
    Terms terms;
    Question question;
};

[[nodiscard]] Asked rightQuestion()
{
    auto asked = Asked {};
    asked.question.path = asked.terms.truth(true);
    asked.question.claim = asked.terms.truth(true);
    return asked;
}

} // namespace

TEST_CASE("verifier.worker.a_lost_process_leaves_one_question_open")
{
    struct Row
    {
        std::string_view option;
        std::string_view reason;
    };

    auto const [option, reason] = GENERATE(Row { testing::EndingOption, "the solver ended by itself" },
                                           Row { testing::SilentOption, "it took too long" });
    CAPTURE(option);
    // The first process is of no use, the others are Z3.
    auto started = 0;
    auto const solver = WorkerSolver::open(
        [&started, option] { return testing::startThisProgram(++started == 1 ? option : SolverOption); },
        SolverLimits { .seconds = 1 });
    REQUIRE(solver.has_value());
    auto const [terms, question] = rightQuestion();
    auto const lost = (*solver)->decide(terms, question);
    REQUIRE(lost.has_value());
    CHECK(lost->answer == Answer::Unknown);
    CHECK(lost->reason == reason);
    CHECK((*solver)->decide(terms, question).value_or(Verdict {}).answer == Answer::Proven);
    CHECK((*solver)->decide(terms, question).value_or(Verdict {}).answer == Answer::Proven);
    CHECK(started == 2);
}

TEST_CASE("verifier.direct.says_the_same_as_the_worker")
{
    auto z3 = loadZ3();
    REQUIRE(z3);
    auto direct = DirectSolver { std::move(z3) };
    CHECK(direct.identity() == testing::theSolver().identity());
    auto asked = rightQuestion();
    CHECK(direct.decide(asked.terms, asked.question).value_or(Verdict {}).answer == Answer::Proven);

    auto const number = asked.terms.unknown(Sort::Integer, "n");
    asked.question.claim = asked.terms.less(number, asked.terms.number(5));
    auto const wrong = direct.decide(asked.terms, asked.question);
    REQUIRE(wrong.has_value());
    CHECK(wrong->answer == Answer::Disproven);
    CHECK(wrong->example.size() == 1);
    CHECK(wrong == testing::theSolver().decide(asked.terms, asked.question));

    // It keeps to the limits by itself.
    auto hasty = DirectSolver { loadZ3(), SolverLimits { .steps = 1 } };
    auto const square = asked.terms.multiply(number, number);
    asked.question.claim = asked.terms.negation(
        asked.terms.equal(asked.terms.multiply(square, number), asked.terms.number(1'000'003)));
    CHECK(hasty.decide(asked.terms, asked.question).value_or(Verdict {}).answer == Answer::Unknown);
}

TEST_CASE("verifier.worker.says_why_there_is_none")
{
    auto const missing = WorkerSolver::open([] { return testing::startThisProgram(testing::MissingOption); });
    CHECK((!missing && missing.error() == SolverError::NotFound));
    auto const notStarted = WorkerSolver::open([] { return std::unique_ptr<SolverProcess> {}; });
    CHECK((!notStarted && notStarted.error() == SolverError::NotRun));
}
