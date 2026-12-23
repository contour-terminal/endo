// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/ClosestName.hpp>

using endo::frontend::ClosestName;
using endo::frontend::distanceBetween;

namespace
{

/// @return Which of the names is the closest one.
[[nodiscard]] std::string closestTo(std::string_view name, std::vector<std::string_view> const& known)
{
    auto closest = ClosestName { name };
    for (auto const candidate: known)
        closest.consider(candidate);
    return closest.best();
}

} // namespace

TEST_CASE("ClosestName: the distance between names", "[frontend][resolver]")
{
    CHECK(distanceBetween("total", "total", 3) == 0);
    CHECK(distanceBetween("totl", "total", 3) == 1);
    CHECK(distanceBetween("tootal", "total", 3) == 1);
    CHECK(distanceBetween("pritnln", "println", 3) == 1);
    CHECK(distanceBetween("abc", "xyz", 3) == 3);
    CHECK(distanceBetween("abc", "xyz", 1) == 2);
    CHECK(distanceBetween("a", "abcdef", 2) == 3);
    CHECK(distanceBetween("", "ab", 2) == 2);
}

TEST_CASE("ClosestName: only names that are close count", "[frontend][resolver]")
{
    CHECK(closestTo("totl", { "tail", "total", "totals" }) == "total");
    CHECK(closestTo("totl", { "tot", "total" }) == "tot");
    CHECK(closestTo("ab", { "a", "abc" }).empty());
    CHECK(closestTo("abc", { "xyz" }).empty());
    CHECK(closestTo("abc", {}).empty());
    CHECK(closestTo("abcd", { "abce", "abcf" }) == "abce");
    CHECK(closestTo(std::string(64, 'a'), { std::string(63, 'a') }).size() == 63);
    CHECK(closestTo(std::string(65, 'a'), { std::string(64, 'a') }).empty());
}
