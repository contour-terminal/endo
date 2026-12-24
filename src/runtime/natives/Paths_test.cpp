// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>

#include <runtime/natives/Paths.hpp>

using namespace endo::runtime;
using natives::PathStyle;

namespace
{

/// A path and what a function makes of it.
struct Row
{
    PathStyle style = PathStyle::Posix;
    std::string_view path;
    std::string_view expected;
};

} // namespace

TEST_CASE("natives.Paths.join")
{
    struct JoinRow
    {
        PathStyle style = PathStyle::Posix;
        std::string_view first;
        std::string_view second;
        std::string_view expected;
    };

    for (auto const& [style, first, second, expected]: {
             JoinRow { .first = "a", .second = "b", .expected = "a/b" },
             JoinRow { .first = "a/", .second = "b", .expected = "a/b" },
             JoinRow { .first = "a", .second = "/b", .expected = "/b" },
             JoinRow { .first = "", .second = "b", .expected = "b" },
             JoinRow { .first = "", .second = "", .expected = "" },
             JoinRow { .first = "a", .second = "", .expected = "a/" },
             JoinRow { .style = PathStyle::Windows, .first = "a", .second = "b", .expected = "a\\b" },
             JoinRow { .style = PathStyle::Windows, .first = "C:\\a", .second = "D:b", .expected = "D:b" },
             JoinRow { .style = PathStyle::Windows, .first = "C:\\a", .second = "\\b", .expected = "C:\\b" },
             JoinRow { .style = PathStyle::Windows,
                       .first = R"(\\server\share\a)",
                       .second = "\\b",
                       .expected = R"(\\server\share\b)" },
             JoinRow { .style = PathStyle::Windows, .first = "C:", .second = "b", .expected = "C:b" },
             // Patterns: `a\*.txt` would be the name `a*.txt`.
             JoinRow { .style = PathStyle::Windows, .first = "a", .second = "*.txt", .expected = "a/*.txt" },
             JoinRow { .style = PathStyle::Windows, .first = "a\\", .second = "?", .expected = "a/?" },
         })
    {
        INFO(first << " and " << second);
        CHECK(natives::pathJoin(style, first, second) == expected);
    }
}

TEST_CASE("natives.Paths.dirname")
{
    for (auto const& [style, path, expected]: {
             Row { .path = "a/b/c", .expected = "a/b" },
             Row { .path = "a/b/", .expected = "a" },
             Row { .path = "a//b", .expected = "a" },
             Row { .path = "a", .expected = "" },
             Row { .path = "a/", .expected = "" },
             Row { .path = "", .expected = "" },
             Row { .path = "/a", .expected = "/" },
             Row { .path = "/", .expected = "/" },
             Row { .style = PathStyle::Windows, .path = "C:\\a/b", .expected = "C:\\a" },
             Row { .style = PathStyle::Windows, .path = "C:\\a", .expected = "C:\\" },
             Row { .style = PathStyle::Windows,
                   .path = R"(\\server\share\a)",
                   .expected = R"(\\server\share\)" },
         })
    {
        INFO(path);
        CHECK(natives::pathDirname(style, path) == expected);
    }
}

TEST_CASE("natives.Paths.basename")
{
    for (auto const& [style, path, expected]: {
             Row { .path = "a/b/c", .expected = "c" },
             Row { .path = "a/b/", .expected = "b" },
             Row { .path = "a", .expected = "a" },
             Row { .path = "", .expected = "" },
             Row { .path = "/", .expected = "" },
             Row { .style = PathStyle::Windows, .path = "C:\\a\\b", .expected = "b" },
             Row { .style = PathStyle::Windows, .path = "C:\\", .expected = "" },
         })
    {
        INFO(path);
        CHECK(natives::pathBasename(style, path) == expected);
    }
}

TEST_CASE("natives.Paths.normalize")
{
    for (auto const& [style, path, expected]: {
             Row { .path = "./a//b/../c/.", .expected = "a/c" },
             Row { .path = "../../a", .expected = "../../a" },
             Row { .path = "/../a", .expected = "/a" },
             Row { .path = "a/b/", .expected = "a/b/" },
             Row { .path = "a/..", .expected = "." },
             Row { .path = "a/../", .expected = "." },
             Row { .path = "", .expected = "" },
             Row { .path = "/", .expected = "/" },
             Row { .style = PathStyle::Windows, .path = "C:/a/../b/", .expected = "C:\\b\\" },
             Row { .style = PathStyle::Windows,
                   .path = "//server/share/../a",
                   .expected = R"(\\server\share\a)" },
             Row { .style = PathStyle::Windows, .path = "a/../C:/b", .expected = R"(.\C:\b)" },
         })
    {
        INFO(path);
        CHECK(natives::pathNormalize(style, path) == expected);
    }
}

TEST_CASE("natives.Paths.isAbsolute")
{
    CHECK(natives::pathIsAbsolute(PathStyle::Posix, "/a"));
    CHECK_FALSE(natives::pathIsAbsolute(PathStyle::Posix, "a/b"));
    CHECK(natives::pathIsAbsolute(PathStyle::Windows, "C:\\a"));
    CHECK(natives::pathIsAbsolute(PathStyle::Windows, R"(\\server\a)"));
    CHECK_FALSE(natives::pathIsAbsolute(PathStyle::Windows, "C:a"));
    CHECK_FALSE(natives::pathIsAbsolute(PathStyle::Windows, "\\a"));
}

TEST_CASE("natives.Paths.separators")
{
    CHECK(natives::pathSeparator(PathStyle::Posix) == "/");
    CHECK(natives::pathSeparator(PathStyle::Windows) == "\\");
    CHECK(natives::pathDelimiter(PathStyle::Posix) == ":");
    CHECK(natives::pathDelimiter(PathStyle::Windows) == ";");
}
