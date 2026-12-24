// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
#include <string>

#include <verifier/SolverProcess.hpp>
#include <verifier/TestSolver.hpp>

using namespace endo::verifier;
using namespace std::chrono_literals;

namespace
{

constexpr auto LongEnough = std::chrono::milliseconds { 60s };

} // namespace

TEST_CASE("verifier.process.asks_the_library")
{
    auto const z3 = testing::startThisProgram(SolverOption);
    REQUIRE(z3);
    CHECK(z3->receive(LongEnough).value_or("").starts_with("Z3 5.5.0"));

    REQUIRE(z3->send("(declare-const x Int)(assert (< 4 x 6))(check-sat)(get-value (x))"));
    CHECK(z3->receive(LongEnough) == "sat\n((x 5))\n");
    // Nothing is left of a question, not even of one that is wrong.
    REQUIRE(z3->send("(assert (< x 6))(check-sat)"));
    CHECK(z3->receive(LongEnough).value_or("").contains("unknown constant x"));
    REQUIRE(z3->send("(declare-const x Bool)(assert (and x (not x)))(check-sat)"));
    CHECK(z3->receive(LongEnough) == "unsat\n");

    // More than a pipe holds.
    auto script = std::string { "(declare-const x Int)" };
    while (script.size() < 300'000)
        script += std::format("(assert (< {} x))", script.size());
    REQUIRE(z3->send(script + "(check-sat)"));
    CHECK(z3->receive(LongEnough) == "sat\n");
}

TEST_CASE("verifier.process.can_end_and_be_silent")
{
    auto const ending = testing::startThisProgram(testing::EndingOption);
    REQUIRE(ending);
    CHECK(ending->receive(LongEnough) == "ends");
    REQUIRE(ending->send("a"));
    CHECK(ending->receive(LongEnough) == std::unexpected(Silence::Ended));
    // Writing to it does not end this process.
    CHECK(ending->send("b") == std::unexpected(Silence::Ended));

    auto const silent = testing::startThisProgram(testing::SilentOption);
    REQUIRE(silent);
    CHECK(silent->receive(LongEnough) == "is silent");
    REQUIRE(silent->send("a"));
    CHECK(silent->receive(50ms) == std::unexpected(Silence::TooLate));

    CHECK(!startSolverProcess("/there/is/no/such/program", {}));
}
