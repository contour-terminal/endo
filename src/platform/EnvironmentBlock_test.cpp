// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>

#include <platform/EnvironmentBlock.hpp>

using namespace endo::platform;

namespace
{
bool contains(std::vector<std::string> const& v, std::string const& s)
{
    return std::ranges::find(v, s) != v.end();
}
} // namespace

TEST_CASE("mergeEnvironment adds new variable")
{
    auto const base = std::vector<std::string> { "A=1" };
    auto const result = mergeEnvironment(base, { { "B", "2" } }, EnvNameCase::Sensitive);
    CHECK(result.size() == 2);
    CHECK(contains(result, "A=1"));
    CHECK(contains(result, "B=2"));
}

TEST_CASE("mergeEnvironment overrides existing variable")
{
    auto const base = std::vector<std::string> { "A=1", "B=2" };
    auto const result = mergeEnvironment(base, { { "A", "9" } }, EnvNameCase::Sensitive);
    CHECK(result.size() == 2);
    CHECK(contains(result, "A=9"));
    CHECK(!contains(result, "A=1"));
    CHECK(contains(result, "B=2"));
}

TEST_CASE("mergeEnvironment case-insensitive override")
{
    auto const base = std::vector<std::string> { "PATH=x" };

    auto const insensitive = mergeEnvironment(base, { { "Path", "y" } }, EnvNameCase::Insensitive);
    REQUIRE(insensitive.size() == 1);
    CHECK(insensitive[0] == "Path=y");

    auto const sensitive = mergeEnvironment(base, { { "Path", "y" } }, EnvNameCase::Sensitive);
    CHECK(sensitive.size() == 2);
    CHECK(contains(sensitive, "PATH=x"));
    CHECK(contains(sensitive, "Path=y"));
}

TEST_CASE("mergeEnvironment keeps drive entries")
{
    auto const base = std::vector<std::string> { "=C:=C:\\x", "A=1" };
    auto const result = mergeEnvironment(base, { { "B", "2" } }, EnvNameCase::Insensitive);
    CHECK(contains(result, "=C:=C:\\x"));
    CHECK(result.size() == 3);
}

TEST_CASE("mergeEnvironment value verbatim")
{
    auto const result = mergeEnvironment({}, { { "X", "a=b c \xC3\xBC" } }, EnvNameCase::Sensitive);
    REQUIRE(result.size() == 1);
    CHECK(result[0] == "X=a=b c \xC3\xBC");
}
