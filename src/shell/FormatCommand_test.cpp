// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <initializer_list>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "FormatCommand.hpp"
#include <format/StrictFormatter.hpp>

#if !defined(_WIN32)
    #include <csignal>

    #include <sys/resource.h>
#endif

namespace
{

namespace fs = std::filesystem;

/// A formatted line as a file of this system has it.
#if defined(_WIN32)
constexpr auto FormattedLine = std::string_view { "let x = 1\r\n" };
#else
constexpr auto FormattedLine = std::string_view { "let x = 1\n" };
#endif

/// Runs `endo format` with these arguments.
[[nodiscard]] int format(core::platform::FileSystem const& files, std::initializer_list<std::string> args)
{
    auto const owned = std::vector<std::string> { args };
    auto pointers = std::vector<char const*> {};
    for (auto const& arg: owned)
        pointers.push_back(arg.c_str());
    return endo::format::runFormatCommand(pointers, files, endo::format::formatStrict);
}

/// @return The number of entries in a folder.
[[nodiscard]] auto entriesOf(fs::path const& folder)
{
    return std::distance(fs::directory_iterator { folder }, fs::directory_iterator {});
}

auto const& native()
{
    return core::platform::NativeFileSystem::instance();
}

} // namespace

TEST_CASE("FormatCommand: a file is replaced, its permissions and links stay", "[format][command]")
{
    auto const folder = core::testing::ScopedTempDir { "endo-format-command-test" };
    auto const file = folder.path() / "a.endo";
    REQUIRE(native().writeFile(file, "let   x = 1\n"));
    auto const permissions = fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_read;
    fs::permissions(file, permissions);
    auto const link = folder.path() / "link.endo";
    auto withoutLinks = std::error_code {}; // Windows allows links only to some.
    fs::create_symlink(file, link, withoutLinks);

    CHECK(format(native(), { withoutLinks ? file.string() : link.string() }) == 0);
    CHECK(native().readFile(file).value_or("") == FormattedLine);
    CHECK(entriesOf(folder.path()) == (withoutLinks ? 1 : 2));
    if (!withoutLinks)
        CHECK(fs::is_symlink(link));
#if !defined(_WIN32)
    CHECK(fs::status(file).permissions() == permissions);
#endif
}

#if !defined(_WIN32)
TEST_CASE("FormatCommand: a write that fails leaves the old file", "[format][command]")
{
    auto const folder = core::testing::ScopedTempDir { "endo-format-command-test" };
    auto const file = folder.path() / "a.endo";
    auto source = std::string {};
    for ([[maybe_unused]] auto const line: std::views::iota(0, 4000))
        source += "let   x = 1\n";
    REQUIRE(native().writeFile(file, source));

    // No file can grow beyond this, as on a full disk.
    constexpr auto Limit = rlim_t { 16384 };
    auto before = rlimit {};
    REQUIRE(getrlimit(RLIMIT_FSIZE, &before) == 0);
    auto limited = before;
    limited.rlim_cur = Limit;
    auto* const handler = std::signal(SIGXFSZ, SIG_IGN);
    REQUIRE(setrlimit(RLIMIT_FSIZE, &limited) == 0);
    auto const exitCode = format(native(), { file.string() });
    REQUIRE(setrlimit(RLIMIT_FSIZE, &before) == 0);
    std::signal(SIGXFSZ, handler);

    CHECK(exitCode != 0);
    CHECK(native().readFile(file).value_or("") == source);
    CHECK(entriesOf(folder.path()) == 1);
}
#endif

TEST_CASE("FormatCommand: a file that cannot be read fails the check", "[format][command]")
{
    auto files = core::platform::testing::InMemoryFileSystem {};
    files.addFile("/work/a.endo", "let x = 1\n");
    CHECK(format(files, { "--check", "/work/a.endo" }) == 0);
    files.denyAccess("/work/a.endo");
    CHECK(format(files, { "--check", "/work/a.endo" }) == 1);
    CHECK(format(files, { "/work/a.endo" }) == 1);
    CHECK(format(files, { "--check", "/work/missing.endo" }) == 1);
}

TEST_CASE("FormatCommand: a read-only file is not written", "[format][command]")
{
    auto files = core::platform::testing::InMemoryFileSystem {};
    files.addFile("/work/a.endo", "let   x = 1\n", fs::perms::owner_read);
    CHECK(format(files, { "/work/a.endo" }) == 1);
    CHECK(files.readFile("/work/a.endo").value_or("") == "let   x = 1\n");
}

TEST_CASE("FormatCommand: a link that leads out of a folder is not followed", "[format][command]")
{
    auto const root = core::testing::ScopedTempDir { "endo-format-command-test" };
    auto const project = root.path() / "project";
    REQUIRE(native().createDirectories(project).has_value());
    REQUIRE(native().createDirectories(root.path() / "other").has_value());
    auto const outside = root.path() / "other" / "x.endo";
    REQUIRE(native().writeFile(outside, "let   x = 1\n"));
    REQUIRE(native().writeFile(project / "a.endo", "let   x = 1\n"));
    // Hidden folders are formatted too.
    REQUIRE(native().createDirectories(project / ".hidden").has_value());
    REQUIRE(native().writeFile(project / ".hidden" / "b.endo", "let   x = 1\n"));
    auto error = std::error_code {};
    fs::create_symlink(outside, project / "link.endo", error);
    if (error)
        SKIP("this system does not let the user make links");

    CHECK(format(native(), { "--recursive", project.string() }) == 0);
    CHECK(native().readFile(project / "a.endo").value_or("") == FormattedLine);
    CHECK(native().readFile(project / ".hidden" / "b.endo").value_or("") == FormattedLine);
    CHECK(native().readFile(outside).value_or("") == "let   x = 1\n");

    CHECK(format(native(), { (project / "link.endo").string() }) == 0);
    CHECK(native().readFile(outside).value_or("") == FormattedLine);
}
