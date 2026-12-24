// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include <verifier/SmtLib.hpp>

using namespace endo::verifier;

TEST_CASE("SmtLib.a_script_says_all_that_is_known")
{
    auto terms = Terms {};
    auto const n = terms.unknown(Sort::Integer, "n");
    terms.always(n, terms.atMost(terms.number(-5), n));
    auto const question = Question { .mark = {},
                                     .path = terms.less(terms.number(0), n),
                                     .claim = terms.negation(terms.equal(n, terms.number(0))) };
    auto const script = toSmtLib(terms, question, { .steps = 7, .seconds = 1 });
    CHECK(script.contains("(set-option :rlimit 7)"));
    CHECK(script.contains("(declare-const t0 Int)"));
    CHECK(script.contains("(define-fun t1 () Int (- 5))"));
    CHECK(script.contains("(define-fun t2 () Bool (<= t1 t0))\n"));
    CHECK(script.contains("(assert t2)\n"));
    CHECK(script.contains("(check-sat)\n(get-value (t0))\n"));
}

TEST_CASE("SmtLib.answers")
{
    auto terms = Terms {};
    auto const n = terms.unknown(Sort::Integer, "n");
    auto const xs = terms.unknown(Sort::Value, "xs");
    auto const length = terms.apply("length", Sort::Integer, { xs });
    auto const question = Question { .mark = {}, .path = terms.truth(true), .claim = terms.less(n, length) };

    CHECK(readAnswer(terms, question, "unsat\n(error \"no model\")\n")->answer == Answer::Proven);
    CHECK(readAnswer(terms, question, "unknown\n")->answer == Answer::Unknown);
    CHECK(readAnswer(terms, question, "timeout\n")->reason == "it took too long");
    auto const wrong = readAnswer(terms, question, "sat\r\n((t0 (- 3))\n (t2 0))\r\n");
    REQUIRE(wrong.has_value());
    CHECK(wrong->answer == Answer::Disproven);
    CHECK(wrong->example
          == std::vector<ExampleValue> { { .name = "n", .value = "-3" },
                                         { .name = "length xs", .value = "0" } });

    // Never a proof by mistake.
    CHECK_FALSE(readAnswer(terms, question, "").has_value());
    CHECK_FALSE(readAnswer(terms, question, "(error \"line 1\")\nunsat\n").has_value());
    CHECK_FALSE(readAnswer(terms, question, "sat\n").has_value());
}

TEST_CASE("Terms.what_is_known_already_is_computed")
{
    auto terms = Terms {};
    auto const n = terms.unknown(Sort::Integer);
    CHECK(terms.add(terms.number(2), terms.number(-3)) == terms.number(-1));
    CHECK(terms.add(n, terms.number(0)) == n);
    CHECK(terms.isTrue(terms.atMost(n, n)));
    CHECK(terms.isFalse(terms.less(terms.number(3), terms.number(3))));
    CHECK(terms.negation(terms.negation(terms.less(n, n))) == terms.less(n, n));
    CHECK(terms.both(terms.truth(false), terms.less(n, terms.number(1))) == terms.truth(false));
    // Larger numbers are left to the solver.
    CHECK_FALSE(terms.isFalse(terms.less(terms.number("9223372036854775807"), terms.number(1))));
    CHECK(terms.unknown(Sort::Integer) != terms.unknown(Sort::Integer));
}
