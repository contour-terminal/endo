// SPDX-License-Identifier: Apache-2.0
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "IsolineRunner.hpp"
#include "TestFileParser.hpp"
#include "TestReporter.hpp"

using namespace endo::test;

namespace
{

/// Writes a test file, reads it as endo-test does, and runs it.
[[nodiscard]] TestResult resultOf(std::string_view text)
{
    auto const folder = core::testing::ScopedTempDir { "endo_test_runner" };
    auto const path = folder / "t.endo";
    std::ofstream { path, std::ios::binary } << text;
    auto const test = TestFileParser::parse(path, "t.endo");
    REQUIRE(test.has_value());
    CHECK(test->mode == TestMode::Isoline);
    auto result = runOnIsoline(*test);
    result.testFile = nullptr; // It ends here.
    return result;
}

} // namespace

TEST_CASE("IsolineRunner.output_and_exit_code_decide")
{
    CHECK(resultOf("# mode: check\n# expect: 5\nprintln 5").outcome == TestOutcome::Pass);
    CHECK(resultOf("# mode: isoline\n# expect: 5\n# expect-exit: 3\nprintln 5\nexit 3").outcome
          == TestOutcome::Pass);

    auto const other = resultOf("# mode: isoline\n# expect: 6\nprintln 5");
    CHECK(other.outcome == TestOutcome::Fail);
    CHECK(other.failureMessage.contains("Expected: \"6\""));
    CHECK(resultOf("# mode: isoline\nprintln 5\nexit 3").outcome == TestOutcome::Fail);

    // The message has the line of the file, with its directives.
    auto const failed = resultOf("# mode: isoline\nlet f (n: i64) = 1 / n\nprintln (f 0)");
    CHECK(failed.outcome == TestOutcome::Fail);
    CHECK(failed.failureMessage.contains("t.endo:2:"));
}

TEST_CASE("IsolineRunner.only_the_expected_error_passes")
{
    CHECK(resultOf("# mode: check\n# expect-error: expected str\nlet x: str = 1").outcome
          == TestOutcome::Pass);
    CHECK(resultOf("# mode: check\n# expect-parse-error: {name}\nprintln \"$name\"").outcome
          == TestOutcome::Pass);
    CHECK(resultOf("# mode: check\n# expect-error: something else\nlet x: str = 1").outcome
          == TestOutcome::Fail);
    CHECK(resultOf("# mode: check\n# expect-error: expected str\nprintln 1").outcome == TestOutcome::Fail);
    CHECK(resultOf("# mode: check\nlet x: str = 1").outcome == TestOutcome::Fail);
}

TEST_CASE("IsolineRunner.errors_are_compared_exactly")
{
    // Not with the name of the file.
    CHECK(resultOf("# mode: check\n# expect-error: t.endo\nlet x: str = 1").outcome == TestOutcome::Fail);
    // Each kind of error has its directive.
    CHECK(resultOf("# mode: check\n# expect-parse-error: expected str\nlet x: str = 1").outcome
          == TestOutcome::Fail);
    CHECK(resultOf("# mode: check\n# expect-error: {name}\nprintln \"$name\"").outcome == TestOutcome::Fail);
    // All errors have to be expected.
    auto const two = std::string { "let x: str = 1\nlet y: bool = 1" };
    CHECK(resultOf("# mode: check\n# expect-error: expected str\n" + two).outcome == TestOutcome::Fail);
    CHECK(
        resultOf("# mode: check\n# expect-error: expected str\n# expect-error: expected bool\n" + two).outcome
        == TestOutcome::Pass);
}

TEST_CASE("IsolineRunner.a_program_that_is_stopped_fails")
{
    // The process of such a program ends with 1.
    auto const result =
        resultOf("# mode: check\n# expect-exit: 1\nlet rec f (x: i64): i64 = f x + f x\nprintln (f 1)");
    CHECK(result.outcome == TestOutcome::Fail);
    CHECK(result.failureMessage.starts_with("The program was stopped: "));
}

TEST_CASE("IsolineRunner.output_must_be_expected")
{
    auto const result = resultOf("# mode: check\nprintln 5");
    CHECK(result.outcome == TestOutcome::Fail);
    CHECK(result.failureMessage.contains("\"5\\n\""));
    CHECK(resultOf("# mode: check\nlet x = 5").outcome == TestOutcome::Pass);
    CHECK(resultOf("# mode: check\n# expect-nonempty:\nprintln 5").outcome == TestOutcome::Pass);
}

TEST_CASE("IsolineRunner.what_is_not_supported_is_skipped")
{
    auto const missing =
        resultOf("# mode: check\n# mock-cwd: /x\n# mock-clipboard: osc52\n# unused-detection:\nprintln 1");
    CHECK(missing.outcome == TestOutcome::Skip);
    CHECK(missing.skipReasons.size() == 3);

    // Once the front end lowers commands, something else takes their place.
    auto const source = std::string { "let f () =\n    (& ls)\nignore (f ())" };
    auto const skipped = resultOf("# mode: check\n" + source);
    CHECK(skipped.outcome == TestOutcome::Skip);
    CHECK(skipped.skipReasons == std::vector<std::string> { "not supported yet: commands" });
    CHECK(resultOf("# mode: check\n# expect-error: any\n" + source).outcome == TestOutcome::Fail);
}

TEST_CASE("TestReporter.skipped_tests_are_grouped_by_reason")
{
    auto const skipped = [](std::vector<std::string> reasons) {
        auto result = TestResult {};
        result.outcome = TestOutcome::Skip;
        result.skipReasons = std::move(reasons);
        return result;
    };
    auto const groups =
        groupSkips({ skipped({ "a", "b" }), skipped({ "b" }), TestResult {}, skipped({ "b", "b" }) });
    REQUIRE(groups.size() == 2);
    CHECK(groups[0].reason == "b");
    CHECK(groups[0].tests == 3);
    CHECK(groups[0].alone == 2);
    CHECK(groups[1].reason == "a");
    CHECK(groups[1].tests == 1);
    CHECK(groups[1].alone == 0);
}
