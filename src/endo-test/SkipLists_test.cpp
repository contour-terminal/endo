// SPDX-License-Identifier: Apache-2.0
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "SkipLists.hpp"

using namespace endo::test;

namespace
{

[[nodiscard]] TestFile testAt(std::string path, TestMode mode = TestMode::Isoline)
{
    auto test = TestFile {};
    test.relativePath = std::move(path);
    test.mode = mode;
    return test;
}

[[nodiscard]] TestResult resultOf(TestFile const& test, TestOutcome outcome)
{
    auto result = TestResult {};
    result.testFile = &test;
    result.outcome = outcome;
    if (outcome == TestOutcome::Skip)
        result.skipReasons = { "a", "b" };
    return result;
}

[[nodiscard]] std::string contentOf(std::filesystem::path const& path)
{
    auto file = std::ifstream { path, std::ios::binary };
    return { std::istreambuf_iterator<char> { file }, {} };
}

} // namespace

TEST_CASE("SkipLists.only_listed_tests_may_be_skipped")
{
    auto const folder = core::testing::ScopedTempDir { "endo_skip_lists" };
    std::filesystem::create_directory(folder / "lists");
    std::filesystem::create_directory(folder / "types");
    std::ofstream { folder / "types/skipped.txt" } << "old.endo  gone\n";

    auto const nested = testAt("lists/Deep/z.endo");
    auto const other = testAt("lists/a.endo");
    auto const passing = testAt("types/p.endo");
    auto const shell = testAt("types/s.endo", TestMode::Prompt);
    auto const results = std::vector { resultOf(nested, TestOutcome::Skip),
                                       resultOf(other, TestOutcome::Skip),
                                       resultOf(passing, TestOutcome::Pass),
                                       resultOf(shell, TestOutcome::Skip) };

    auto const paths = std::vector<std::filesystem::path> {
        "lists/Deep/z.endo", "lists/a.endo", "types/p.endo", "types/s.endo"
    };

    auto const before = SkipLists::read(folder.path());
    REQUIRE(before.has_value());
    auto const unlisted = before->judge(results[0]);
    CHECK(unlisted.outcome == TestOutcome::Fail);
    CHECK(unlisted.failureMessage == "Skipped, but not listed in lists/skipped.txt: a; b");
    CHECK(before->judge(results[2]).outcome == TestOutcome::Pass);
    CHECK(before->judge(results[3]).outcome == TestOutcome::Skip);
    CHECK(before->missingTests(paths) == std::vector<std::string> { "types/old.endo" });

    // One for another system is skipped only here, so no list has it.
    auto elsewhere = resultOf(other, TestOutcome::Skip);
    elsewhere.isForOtherSystem = true;
    CHECK(before->judge(elsewhere).outcome == TestOutcome::Skip);

    REQUIRE(SkipLists::write(folder.path(), results).has_value());
    CHECK(contentOf(folder / "lists/skipped.txt") == "Deep/z.endo  a; b\na.endo  a; b\n");
    CHECK_FALSE(std::filesystem::exists(folder / "types/skipped.txt"));

    auto const after = SkipLists::read(folder.path());
    REQUIRE(after.has_value());
    CHECK(after->judge(results[0]).outcome == TestOutcome::Skip);
    CHECK(after->missingTests(paths).empty());
    auto const running = after->judge(resultOf(nested, TestOutcome::Pass));
    CHECK(running.outcome == TestOutcome::Fail);
    CHECK(running.failureMessage == "It runs now: remove it from the list lists/skipped.txt");
}
