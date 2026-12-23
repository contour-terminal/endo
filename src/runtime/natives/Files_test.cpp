// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <expected>
#include <filesystem>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <runtime/natives/Files.hpp>
#include <runtime/natives/SystemText.hpp>

using namespace endo::runtime;
using namespace std::string_view_literals;

namespace
{

/// A directory of its own for each test.
struct Fixture
{
    core::testing::ScopedTempDir directory { "endo_natives_files" };
    core::platform::NativeFileSystem system;
    core::platform::testing::TestWorkingDirectory workingDirectory { directory.string() };
    std::unique_ptr<natives::EntryReader> entries = natives::nativeEntryReader();
    natives::PathStyle style = natives::nativeSystemConventions().pathStyle;
    natives::Files files {
        { .files = system, .directory = workingDirectory, .entries = *entries, .pathStyle = style }
    };

    Fixture() = default;

    /// The text of a path in the directory.
    [[nodiscard]] std::string path(std::string_view name) const
    {
        return natives::fromSystemPath(directory / name);
    }

    /// Makes a file.
    void write(std::string_view name, std::string_view content) const
    {
        REQUIRE(files.writeAll(path(name), content));
    }

    /// Makes a directory.
    void makeDirectory(std::string_view name) const { REQUIRE(system.createDirectory(directory / name)); }

    /// The names that `ls` finds for a path in the directory.
    [[nodiscard]] std::vector<std::string> names(std::string_view name) const
    {
        auto const list = files.list(path(name));
        REQUIRE(list);
        auto result = std::vector<std::string> {};
        std::ranges::transform(*list, std::back_inserter(result), &natives::FileInfo::name);
        return result;
    }
};

using Names = std::vector<std::string>;

} // namespace

TEST_CASE("natives.Files.list")
{
    auto const fixture = Fixture {};
    fixture.write("b.txt", "12345");
    fixture.write(".hidden", "");
    fixture.write("a.md", "");
    fixture.makeDirectory("c[1]");
    fixture.write("c[1]/x", "");
    std::filesystem::last_write_time(fixture.directory / "b.txt",
                                     std::filesystem::file_time_type::clock::now()
                                         - std::chrono::hours { 48 });

    CHECK(fixture.names("") == Names { ".hidden", "a.md", "b.txt", "c[1]" });
    CHECK(fixture.names("?.*") == Names { "a.md", "b.txt" });
    CHECK(fixture.names("*.zip").empty());
    CHECK(fixture.names("c[1]/*") == Names { "x" });

    auto const file = fixture.files.list(fixture.path("b.txt"));
    REQUIRE(file);
    REQUIRE(file->size() == 1);
    CHECK(file->front().name == "b.txt");
    CHECK(file->front().path == fixture.path("b.txt"));
    CHECK(file->front().size == 5);
    CHECK((file->front().mode & 0400) != 0);
    CHECK_FALSE(file->front().isDir);
    CHECK_FALSE(file->front().isSymlink);
    CHECK(file->front().target.empty());
    auto const now =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
            .count();
    auto const age = now - file->front().mtime.epoch;
    CHECK(age >= 48 * 3600);
    CHECK(age < 49 * 3600);

    CHECK_FALSE(fixture.files.list(fixture.path("missing")));
    CHECK_FALSE(fixture.files.list(fixture.path("missing/*")));
    CHECK_FALSE(fixture.files.list("a\0b"sv));
}

TEST_CASE("natives.Files.list.relativePath")
{
    // The files are in memory, so that the working directory of the test itself does not matter.
    class Entries final: public natives::EntryReader
    {
      public:
        [[nodiscard]] std::expected<natives::EntryStatus, std::error_code> read(
            std::filesystem::path const& /*path*/) const override
        {
            return natives::EntryStatus {};
        }
    };

    auto const system = core::platform::testing::InMemoryFileSystem {};
    auto const workingDirectory = core::platform::testing::TestWorkingDirectory { "/work" };
    auto const entries = Entries {};
    auto const files =
        natives::Files { { .files = system, .directory = workingDirectory, .entries = entries } };
    for (auto const& [path, expected]: { std::pair { "./a//b"sv, "/work/a/b"sv },
                                         std::pair { "link/../b"sv, "/work/link/../b"sv },
                                         std::pair { "/other/b"sv, "/other/b"sv } })
    {
        INFO(path);
        auto const list = files.list(path);
        REQUIRE(list);
        CHECK(list->front().path == expected);
    }
}

TEST_CASE("natives.Files.open")
{
    auto fixture = Fixture {};
    auto& files = fixture.files;
    fixture.write("old", "content");

    CHECK_FALSE(files.open(fixture.path("old"), "x"));
    CHECK_FALSE(files.open(fixture.path("missing"), "r"));
    CHECK_FALSE(files.open(fixture.path("missing"), "rw"));
    CHECK_FALSE(files.open(fixture.path(""), "r"));

    CHECK(files.open(fixture.path("old"), "a"));
    CHECK(files.readAll(fixture.path("old")) == "content");
    auto const both = files.open(fixture.path("old"), "rw");
    REQUIRE(both);
    CHECK(files.readLine(*both) == "content");
    CHECK(files.open(fixture.path("old"), "w"));
    CHECK(files.size(fixture.path("old")) == 0);

    CHECK(files.open(fixture.path("new"), "w"));
    CHECK(files.exists(fixture.path("new")));
    CHECK(files.open(fixture.path("appended"), "a"));
    CHECK(files.exists(fixture.path("appended")));
}

TEST_CASE("natives.Files.readLine")
{
    auto fixture = Fixture {};
    auto& files = fixture.files;
    REQUIRE(fixture.system.writeFile(fixture.directory / "lines", "one\r\n\n\xFF\nlast\n"));
    auto const file = files.open(fixture.path("lines"), "r");
    REQUIRE(file);
    CHECK(files.readLine(*file) == "one\r");
    CHECK(files.readLine(*file) == "");
    CHECK_FALSE(files.readLine(*file));
    CHECK(files.readLine(*file) == "last");
    CHECK(files.readLine(*file) == std::nullopt);

    files.close(*file);
    files.close(*file);
    CHECK_FALSE(files.readLine(*file));
    CHECK_FALSE(files.readLine(12'345));

    auto const written = files.open(fixture.path("written"), "w");
    REQUIRE(written);
    CHECK_FALSE(files.readLine(*written));
}

TEST_CASE("natives.Files.wholeFiles")
{
    auto const fixture = Fixture {};
    auto const& files = fixture.files;
    auto const file = fixture.path("file");
    CHECK(files.appendAll(file, "a\r\n"));
    CHECK(files.appendAll(file, "\u00E4"));
    CHECK(files.readAll(file) == "a\r\n\u00E4");
    CHECK(files.size(file) == 5);
    CHECK(files.writeAll(file, "new"));
    CHECK(files.readAll(file) == "new");

    // The second one is longer than what is read at once.
    auto const large = std::string(100'000, 'x');
    CHECK(files.writeAll(file, large));
    CHECK(files.readAll(file) == large);

    REQUIRE(fixture.system.writeFile(fixture.directory / "wrong", "\xFF"));
    CHECK_FALSE(files.readAll(fixture.path("wrong")));
    CHECK_FALSE(files.readAll(fixture.path("missing")));
    CHECK_FALSE(files.readAll(fixture.path("")));
    CHECK_FALSE(files.writeAll(fixture.path("missing/file"), ""));
    CHECK_FALSE(files.appendAll(fixture.path("missing/file"), ""));
    CHECK_FALSE(files.size(fixture.path("")));
    CHECK_FALSE(files.size(fixture.path("missing")));
}

TEST_CASE("natives.Files.existsAndRemove")
{
    auto const fixture = Fixture {};
    auto const& files = fixture.files;
    fixture.write("file", "");
    fixture.makeDirectory("full");
    fixture.write("full/file", "");

    CHECK(files.exists(fixture.path("file")));
    CHECK(files.exists(fixture.path("full")));
    CHECK_FALSE(files.exists(fixture.path("missing")));

    CHECK_FALSE(files.remove(fixture.path("full")));
    CHECK(files.remove(fixture.path("full/file")));
    CHECK(files.remove(fixture.path("full")));
    CHECK_FALSE(files.exists(fixture.path("full")));
    CHECK(files.remove(fixture.path("missing")));
    CHECK(files.remove(fixture.path("file/below")));
    CHECK(files.exists(fixture.path("file")));
}

TEST_CASE("natives.Files.symbolicLinks")
{
    auto const fixture = Fixture {};
    auto const& files = fixture.files;
    fixture.makeDirectory("directory");
    auto error = std::error_code {};
    std::filesystem::create_directory_symlink("directory", fixture.directory / "link", error);
    if (error)
        SKIP("this account may not make symbolic links");
    std::filesystem::create_symlink("nowhere", fixture.directory / "dangling", error);
    REQUIRE_FALSE(error);

    auto const list = files.list(fixture.path(""));
    REQUIRE(list);
    REQUIRE(list->size() == 3);
    CHECK((*list)[0].target == "nowhere");
    CHECK((*list)[2].isSymlink);
    CHECK((*list)[2].target == "directory");
    CHECK_FALSE((*list)[2].isDir);
    CHECK((*list)[1].isDir);

    CHECK_FALSE(files.exists(fixture.path("dangling")));
    CHECK(files.remove(fixture.path("link")));
    CHECK(files.exists(fixture.path("directory")));
    CHECK(files.remove(fixture.path("dangling")));
    CHECK(fixture.names("") == Names { "directory" });
}
