// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

#include <commands/Patterns.hpp>

using namespace endo::commands;
using core::platform::NativeFileSystem;
using core::platform::testing::InMemoryFileSystem;

namespace
{

using Paths = std::vector<std::string>;

/// The working directory in the file system of fileSystemWith().
constexpr auto WorkingDirectory = std::string_view { "/w" };

/// A file system with empty files at these paths, seen from the working directory.
InMemoryFileSystem fileSystemWith(Paths const& files)
{
    auto fileSystem = InMemoryFileSystem {};
    fileSystem.addDirectory(WorkingDirectory);
    for (auto const& file: files)
        fileSystem.addFile(std::filesystem::path { WorkingDirectory } / file, "");
    return fileSystem;
}

/// Lets a search go on.
bool goOn()
{
    return false;
}

} // namespace

TEST_CASE("Patterns.expand")
{
    struct Row
    {
        std::string_view pattern;
        Paths files;
        Paths expected;
        PathStyle style = PathStyle::Posix;
    };

    for (auto const& [pattern, files, expected, style]: {
             Row { .pattern = "a*c", .files = { "ac", "abbc", "acb", "d/ac" }, .expected = { "abbc", "ac" } },
             Row {
                 .pattern = "a?", .files = { "a", "ab", "a\u00E4", "abc" }, .expected = { "ab", "a\u00E4" } },
             Row { .pattern = "[a-cx]", .files = { "b", "x", "d", "-" }, .expected = { "b", "x" } },
             Row { .pattern = "[!a-c]", .files = { "b", "d" }, .expected = { "d" } },
             Row { .pattern = "d*/?/[x]",
                   .files = { "d1/a/x", "d2/b/x", "d2/b/y", "e/a/x" },
                   .expected = { "d1/a/x", "d2/b/x" } },
             Row { .pattern = "/w/*", .files = { "a" }, .expected = { "/w/a" } },
             Row { .pattern = "*/", .files = { "a/x", "b" }, .expected = { "a/" } },
             // Hidden names.
             Row { .pattern = "*", .files = { ".a", "a" }, .expected = { "a" } },
             Row { .pattern = "[.]a", .files = { ".a" }, .expected = {} },
             Row { .pattern = "?a", .files = { ".a" }, .expected = {} },
             Row { .pattern = "[!x]a", .files = { ".a" }, .expected = {} },
             Row { .pattern = "**", .files = { "a/.b/c", "a/d" }, .expected = { "a", "a/d" } },
             Row { .pattern = ".*", .files = { ".a", "a" }, .expected = { ".a" } },
             Row { .pattern = "**/x",
                   .files = { "x", "a/x", "a/b/x", ".c/x" },
                   .expected = { "a/b/x", "a/x", "x" } },
             Row { .pattern = "a/**", .files = { "a/x", "a/b/y" }, .expected = { "a/b", "a/b/y", "a/x" } },
             Row { .pattern = "/w/**/x", .files = { "a/x" }, .expected = { "/w/a/x" } },
             // Each file once.
             Row { .pattern = "**//**/x", .files = { "a/b/x" }, .expected = { "a/b/x" } },
             Row { .pattern = "**/**",
                   .files = { "a/b" },
                   .expected = { "a", "a/b" },
                   .style = PathStyle::Windows },
             Row { .pattern = R"(src\\**)",
                   .files = { "src/a/b" },
                   .expected = { R"(src\a)", R"(src\a\b)" },
                   .style = PathStyle::Windows },
             // Only exactly `**` goes into directories.
             Row { .pattern = "***", .files = { "a", "d/b" }, .expected = { "a", "d" } },
             // As in `& rm *$"{x}"*` with an empty `x`: the lowering writes the second run of stars as `***`,
             // so that what comes out is not `**`, and `rm` gets the names of this folder only.
             Row { .pattern = "****", .files = { "a", "d/b" }, .expected = { "a", "d" } },
             Row { .pattern = "***/x", .files = { "x", "a/x", "a/b/x" }, .expected = { "a/x" } },
             // `^` negates a set, as `!` does.
             Row { .pattern = "[^ab]", .files = { "a", "b", "c", "^" }, .expected = { "^", "c" } },
             // Ordinary characters.
             Row { .pattern = R"(\**)", .files = { "*a", "ba" }, .expected = { "*a" } },
             Row { .pattern = R"([\]a])", .files = { "]", "a", "b" }, .expected = { "]", "a" } },
             Row { .pattern = "[a*", .files = { "[ab", "a" }, .expected = { "[ab" } },
             Row { .pattern = R"(\a\b*)", .files = { "abc" }, .expected = { "abc" } },
             Row { .pattern = "[]a]", .files = { "]", "a", "b" }, .expected = { "]", "a" } },
             Row { .pattern = "[a-]", .files = { "a", "-", "b" }, .expected = { "./-", "a" } },
             // The order, and names that look like an option.
             Row { .pattern = "*",
                   .files = { "b", "\u00E4", "B", "-a" },
                   .expected = { "./-a", "B", "b", "\u00E4" } },
             // On Windows.
             Row { .pattern = R"(a\b/*)",
                   .files = { "a/b/c" },
                   .expected = { R"(a\b/c)" },
                   .style = PathStyle::Windows },
             Row { .pattern = R"(a\\\[b\]\*)",
                   .files = { "a/[b]/c", "a/[b]*" },
                   .expected = { R"(a\[b]*)" },
                   .style = PathStyle::Windows },
         })
    {
        INFO(pattern);
        auto const result = expand(pattern, fileSystemWith(files), WorkingDirectory, style, goOn);
        CHECK(result.value_or(Paths {}) == expected);
    }
}

TEST_CASE("Patterns.expand.no_match")
{
    auto const result = expand("*.tmp", fileSystemWith({ "a" }), WorkingDirectory, NativePathStyle, goOn);
    REQUIRE_FALSE(result);
    CHECK(std::get<CommandError>(result.error()).code == 1);
    CHECK(std::get<CommandError>(result.error()).message == "no file matches '*.tmp'");
}

TEST_CASE("Patterns.expand.no_match_on_windows")
{
    auto const result =
        expand(R"(src\*.c)", fileSystemWith({ "src/a.c" }), WorkingDirectory, PathStyle::Windows, goOn);
    REQUIRE_FALSE(result);
    CHECK(std::get<CommandError>(result.error()).message.contains("use '/' between directories"));
}

TEST_CASE("Patterns.expand.not_valid")
{
    struct Row
    {
        std::string_view pattern;
        std::string_view expected;
        PathStyle style = PathStyle::Posix;
    };

    for (auto const& [pattern, expected, style]: {
             Row { .pattern = "[!9-0]*",
                   .expected = "'[!9-0]*' is not a valid pattern: the range '9-0' is reversed" },
             Row { .pattern = "a/D:/*",
                   .expected = "'a/D:/*' is not a valid pattern: the drive 'D:' is not at the start",
                   .style = PathStyle::Windows },
         })
    {
        INFO(pattern);
        auto const result = expand(pattern, fileSystemWith({ "a/x" }), WorkingDirectory, style, goOn);
        REQUIRE_FALSE(result);
        CHECK(std::get<CommandError>(result.error()).code == 1);
        CHECK(std::get<CommandError>(result.error()).message == expected);
    }
}

TEST_CASE("Patterns.expand.stop")
{
    // The second question is the one before the directory `a`.
    auto questions = 0;
    auto const result = expand("**/x", fileSystemWith({ "a/b/x" }), WorkingDirectory, NativePathStyle, [&] {
        ++questions;
        return questions == 2;
    });
    REQUIRE_FALSE(result);
    CHECK(std::holds_alternative<Stopped>(result.error()));
    CHECK(questions == 2);
}

TEST_CASE("Patterns.expand.name_not_utf8")
{
    if (NativePathStyle == PathStyle::Windows)
        SKIP("names are UTF-16 there");
    CHECK(expand("a?", fileSystemWith({ "a\xFF" }), WorkingDirectory, NativePathStyle, goOn).value()
          == Paths { "a\xFF" });
    CHECK(expand(quote("a\xFF"), fileSystemWith({ "a\xFF" }), WorkingDirectory, NativePathStyle, goOn).value()
          == Paths { "a\xFF" });
}

TEST_CASE("Patterns.expand.many_stars")
{
    // Takes far longer than anybody waits if every `*` is tried with every length.
    auto const name = std::string(200, 'a');
    CHECK_FALSE(
        expand("*a*a*a*a*a*a*a*a*a*a*b", fileSystemWith({ name }), WorkingDirectory, NativePathStyle, goOn));
}

TEST_CASE("Patterns.expand.symbolic_links")
{
    auto const directory = core::testing::ScopedTempDir { "endo-patterns" };
    std::filesystem::create_directories(directory.path() / "a" / "b");
    auto error = std::error_code {};
    std::filesystem::create_directory_symlink(
        directory.path() / "a", directory.path() / "a" / "b" / "up", error);
    if (error)
        SKIP("symbolic links are not allowed");
    auto const& fileSystem = NativeFileSystem::instance();
    CHECK(expand("**/b", fileSystem, directory.path(), PathStyle::Posix, goOn).value() == Paths { "a/b" });
    std::filesystem::create_symlink(directory.path() / "nowhere", directory.path() / "broken");
    CHECK(expand("broken", fileSystem, directory.path(), PathStyle::Posix, goOn).value()
          == Paths { "broken" });
    CHECK(expand("a/b/*/b", fileSystem, directory.path(), PathStyle::Posix, goOn).value()
          == Paths { "a/b/up/b" });
}

TEST_CASE("Patterns.expand.unreadable_directory")
{
    auto const directory = core::testing::ScopedTempDir { "endo-patterns" };
    auto const locked = directory.path() / "locked";
    std::filesystem::create_directory(locked);
    std::filesystem::permissions(locked, std::filesystem::perms::none);
    auto const& fileSystem = NativeFileSystem::instance();
    if (fileSystem.listDirectory(locked))
        SKIP("this user can read every directory");
    auto const result = expand("locked/*", fileSystem, directory.path(), PathStyle::Posix, goOn);
    REQUIRE_FALSE(result);
    CHECK(std::get<CommandError>(result.error()).code == 1);
    CHECK(std::get<CommandError>(result.error()).message.starts_with("cannot expand 'locked/*': "));
}

TEST_CASE("Patterns.quote")
{
    CHECK(quote(R"(a*?[]\-/)") == R"(a\*\?\[\]\\-/)");
}

TEST_CASE("Patterns.expand.quoted")
{
    if (NativePathStyle == PathStyle::Windows)
        SKIP("there are no such names");
    auto const directory = core::testing::ScopedTempDir { "endo-patterns" };
    auto const& fileSystem = NativeFileSystem::instance();
    for (auto const* const name: { "a\nb", "a\\b", "[a]", "*" })
    {
        INFO(name);
        REQUIRE(fileSystem.writeFile(directory.path() / name, ""));
        CHECK(expand(quote(name), fileSystem, directory.path(), NativePathStyle, goOn).value()
              == Paths { name });
    }
}

TEST_CASE("Patterns.expand.code_point_0")
{
    using namespace std::string_view_literals;
    auto const directory = core::testing::ScopedTempDir { "endo-patterns" };
    auto const& fileSystem = NativeFileSystem::instance();
    REQUIRE(fileSystem.writeFile(directory.path() / "keep", ""));
    auto const result = expand(quote("keep\0z"sv), fileSystem, directory.path(), NativePathStyle, goOn);
    REQUIRE_FALSE(result);
    CHECK(std::get<CommandError>(result.error()).message == "no file matches 'keep\0z'"sv);
}
