// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/natives/Json.hpp>

using namespace endo::runtime;

TEST_CASE("natives.Json.values")
{
    struct Row
    {
        std::string_view path;
        std::string_view json;
        std::vector<std::string> expected;
    };

    for (auto const& [path, json, expected]: {
             Row { .path = ".items[].name",
                   .json = R"({"items": [{"name": "b"}, {"x": 1}, {"name": "a"}]})",
                   .expected = { "b", "a" } },
             Row { .path = ".[2]", .json = "[0, [1, 1], 2, 3]", .expected = { "2" } },
             Row { .path = "[][1]", .json = "[[1, 2], [3], [4, 5]]", .expected = { "2", "5" } },
             Row { .path = ".a", .json = R"([{"a": 1}])", .expected = {} },
             Row { .path = "[]", .json = R"({"a": 1})", .expected = {} },
             Row { .path = "[99999999999999999999]", .json = "[1]", .expected = {} },
             Row { .path = "[]",
                   .json = R"(["a\"\u00e4\ud83d\ude00", true, false, null, {"b": 1}, [2]])",
                   .expected = { "a\"ä\U0001F600", "true", "false", "null" } },
             Row { .path = "[]",
                   .json = "[0, -0, -12, 123456789012345678901234567890]",
                   .expected = { "0", "-0", "-12", "123456789012345678901234567890" } },
             Row { .path = "[]",
                   .json = "[1.0, 1e3, -0.0, 1e-999]",
                   .expected = { "1.0", "1000.0", "-0.0", "0.0" } },
             Row { .path = ".a.b",
                   .json = R"({"a": {"b": 1}, "c": 0, "a": {"b": 2, "b": 3}})",
                   .expected = { "3" } },
             Row { .path = ".a[]", .json = R"({"a": [1, 2], "a": 3})", .expected = {} },
         })
    {
        INFO(path << " of " << json);
        CHECK(natives::jsonQuery(path, json) == expected);
    }
}

TEST_CASE("natives.Json.errors")
{
    using namespace std::string_view_literals;

    struct Row
    {
        std::string_view path;
        std::string_view json;
        std::string_view expected;
    };

    for (auto const& [path, json, expected]: {
             Row { .path = "", .json = "1", .expected = "the path is empty" },
             Row { .path = "a", .json = "1", .expected = "the path has no . or [ in front of a" },
             Row { .path = ".a..b", .json = "1", .expected = "the path has a . without a name" },
             Row { .path = "[1", .json = "1", .expected = "the path has a [ without a ]" },
             Row { .path = "[-1]", .json = "1", .expected = "the path has [-1], which is not a number" },
             Row { .path = ".a", .json = "", .expected = "the text is not JSON, as byte 1 shows" },
             Row { .path = ".a", .json = "[1] 2", .expected = "the text is not JSON, as byte 5 shows" },
             Row { .path = ".a", .json = "1\0"sv, .expected = "the text is not JSON, as byte 2 shows" },
             Row {
                 .path = ".a", .json = R"(["\ud800"])", .expected = "the text is not JSON, as byte 9 shows" },
             Row {
                 .path = ".a", .json = R"(["\udc00"])", .expected = "the text is not JSON, as byte 8 shows" },
             Row { .path = ".a",
                   .json = "[1e309]",
                   .expected = "the text has a number too large for an f64, before byte 6" },
         })
    {
        INFO(path << " of " << json);
        auto const result = natives::jsonQuery(path, json);
        REQUIRE_FALSE(result);
        CHECK(result.error() == expected);
    }
}

TEST_CASE("natives.Json.deeply_nested")
{
    constexpr auto Depth = std::size_t { 1'000'000 };
    CHECK(natives::jsonQuery("[]", std::string(Depth, '[') + std::string(Depth, ']'))
          == std::vector<std::string> {});
}
