// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <istream>
#include <iterator>
#include <memory>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <commands/Patterns.hpp>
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
        // With `/` in front of the name: on Windows, a `\` in front of `*` or `?` makes it ordinary.
        auto const list = files.list(std::format("{}/{}", natives::fromSystemPath(directory.path()), name));
        REQUIRE(list);
        auto result = std::vector<std::string> {};
        std::ranges::transform(*list, std::back_inserter(result), &natives::FileInfo::name);
        return result;
    }
};

using Names = std::vector<std::string>;

/// Describes entries by their names.
class FakeEntries final: public natives::EntryReader
{
  public:
    [[nodiscard]] std::expected<natives::EntryStatus, std::error_code> read(
        std::filesystem::path const& path) const override
    {
        if (path.filename() == "gone")
            return std::unexpected(std::make_error_code(std::errc::no_such_file_or_directory));
        if (path.filename() == "locked")
            return std::unexpected(std::make_error_code(std::errc::permission_denied));
        return natives::EntryStatus {};
    }
};

/// The text `part`, after which reading fails.
class BrokenText final: public std::streambuf
{
  protected:
    int_type underflow() override
    {
        if (_wasRead)
            throw std::runtime_error("the disk is broken");
        _wasRead = true;
        setg(_text.data(), _text.data(), _text.data() + _text.size());
        return traits_type::to_int_type(_text.front());
    }

  private:
    std::string _text = "part";
    bool _wasRead = false;
};

/// A stream with BrokenText.
class BrokenStream final: public std::istream
{
  public:
    BrokenStream(): std::istream { nullptr } { rdbuf(&_text); }

  private:
    BrokenText _text;
};

/// Has only files that cannot be read to their end.
class BrokenFileSystem final: public core::platform::FileSystem
{
  public:
    using Path = std::filesystem::path;
    template <typename T>
    using Result = std::expected<T, std::string>;

    [[nodiscard]] Result<std::unique_ptr<std::istream>> openRead(Path const& /*path*/) const override
    {
        return std::make_unique<BrokenStream>();
    }

    // The tests need none of these.
    [[nodiscard]] bool exists(Path const& /*path*/) const override { return true; }

    [[nodiscard]] bool isDirectory(Path const& /*path*/) const override { return false; }

    [[nodiscard]] bool isRegularFile(Path const& /*path*/) const override { return true; }

    [[nodiscard]] bool isSymlink(Path const& /*path*/) const override { return false; }

    [[nodiscard]] bool isExecutableFile(Path const& /*path*/) const override { return false; }

    [[nodiscard]] Path weaklyCanonical(Path const& path) const override { return path; }

    [[nodiscard]] Path currentPath() const override { return {}; }

    [[nodiscard]] Result<std::string> readFile(Path const& /*path*/) const override { return refused(); }

    [[nodiscard]] Result<void> writeFile(Path const& /*path*/, std::string_view /*content*/) const override
    {
        return refused();
    }

    [[nodiscard]] Result<void> appendFile(Path const& /*path*/, std::string_view /*content*/) const override
    {
        return refused();
    }

    [[nodiscard]] Result<std::unique_ptr<std::ostream>> openWrite(
        Path const& /*path*/, core::platform::WriteMode /*mode*/) const override
    {
        return refused();
    }

    [[nodiscard]] Result<std::unique_ptr<std::iostream>> openReadWrite(Path const& /*path*/) const override
    {
        return refused();
    }

    [[nodiscard]] Result<void> createDirectory(Path const& /*path*/) const override { return refused(); }

    [[nodiscard]] Result<void> createDirectories(Path const& /*path*/) const override { return refused(); }

    [[nodiscard]] Result<bool> remove(Path const& /*path*/) const override { return refused(); }

    [[nodiscard]] Result<std::uintmax_t> removeAll(Path const& /*path*/) const override { return refused(); }

    [[nodiscard]] Result<void> copyFile(Path const& /*from*/,
                                        Path const& /*to*/,
                                        core::platform::OverwritePolicy /*policy*/) const override
    {
        return refused();
    }

    [[nodiscard]] Result<void> rename(Path const& /*from*/, Path const& /*to*/) const override
    {
        return refused();
    }

    [[nodiscard]] Result<std::vector<DirectoryEntry>> listDirectory(Path const& /*path*/) const override
    {
        return refused();
    }

    [[nodiscard]] core::Generator<DirectoryEntry> walkDirectoryRecursive(
        Path /*path*/, std::error_code* /*outError*/) const override
    {
        co_return;
    }

    [[nodiscard]] Result<std::uintmax_t> fileSize(Path const& /*path*/) const override { return refused(); }

    [[nodiscard]] Result<std::filesystem::file_time_type> lastWriteTime(Path const& /*path*/) const override
    {
        return refused();
    }

    [[nodiscard]] Result<std::filesystem::perms> permissions(Path const& /*path*/) const override
    {
        return refused();
    }

    [[nodiscard]] Result<void> setPermissions(Path const& /*path*/,
                                              std::filesystem::perms /*perms*/) const override
    {
        return refused();
    }

    [[nodiscard]] Result<Path> createTempFile(std::string_view /*prefix*/) const override
    {
        return refused();
    }

  private:
    /// The answer of everything else.
    static std::unexpected<std::string> refused()
    {
        return std::unexpected<std::string> { "not in this test" };
    }
};

} // namespace

TEST_CASE("natives.Files.relative_paths_start_at_the_working_directory")
{
    // It is not the one of the process.
    auto fixture = Fixture {};
    fixture.makeDirectory("sub");
    REQUIRE(fixture.files.writeAll("sub/a.txt", "one"));
    REQUIRE(fixture.files.appendAll("sub/a.txt", "\n"));
    CHECK(fixture.files.readAll(fixture.path("sub/a.txt")) == "one\n");
    CHECK(fixture.files.readAll("sub/a.txt") == "one\n");
    CHECK(fixture.files.size("sub/a.txt") == 4);
    auto const file = fixture.files.open("sub/a.txt", "r");
    REQUIRE(file.has_value());
    fixture.files.close(*file); // Windows does not delete an open file.
    auto const list = fixture.files.list("sub");
    REQUIRE(list.has_value());
    REQUIRE(list->size() == 1);
    // With the separators of the system.
    CHECK(list->front().path == natives::fromSystemPath(fixture.directory.path() / "sub" / "a.txt"));
    CHECK(fixture.files.exists("sub/a.txt"));
    REQUIRE(fixture.files.remove("sub/a.txt"));
    CHECK_FALSE(fixture.files.exists("sub/a.txt"));
}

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

TEST_CASE("natives.Files.list.quoted")
{
    auto const system = core::platform::testing::InMemoryFileSystem {};
    auto const workingDirectory = core::platform::testing::TestWorkingDirectory { "/" };
    auto const entries = FakeEntries {};
    for (auto const* const file: { "/d/photos [2024]/a.jpg", "/d/photos [2024]/.b", "/d/x[1]", "/d/x1" })
        REQUIRE(system.writeFile(file, ""));

    for (auto const style: { natives::PathStyle::Posix, natives::PathStyle::Windows })
    {
        CAPTURE(style == natives::PathStyle::Windows);
        auto const files = natives::Files {
            { .files = system, .directory = workingDirectory, .entries = entries, .pathStyle = style }
        };
        auto const names = [&files](std::string_view path) {
            auto const list = files.list(path);
            REQUIRE(list);
            auto result = Names {};
            std::ranges::transform(*list, std::back_inserter(result), &natives::FileInfo::name);
            return result;
        };

        CHECK(names(R"(/d/photos \[2024\])") == Names { ".b", "a.jpg" });
        CHECK(names(R"(/d/photos \[2024\]/*.jpg)") == Names { "a.jpg" });
        CHECK(names(R"(/d/photos \[2024\]/*)") == Names { ".b", "a.jpg" });
        CHECK(names(R"(/d/x\[1\])") == Names { "x[1]" });
        CHECK(names("/d/x[1]") == Names { "x1" });

        auto const file = files.list(R"(/d/x\[1\])");
        REQUIRE(file);
        CHECK(file->front().path == (style == natives::PathStyle::Windows ? R"(\d\x[1])" : "/d/x[1]"));

        CHECK_FALSE(files.list("/d/[z-a]"));
    }
}

TEST_CASE("natives.Files.list.quoted.onDisk")
{
    auto const fixture = Fixture {};
    fixture.makeDirectory("photos [2024]");
    fixture.write("photos [2024]/a.jpg", "");
    auto const quoted = [&fixture](std::string_view name) {
        return endo::commands::quote(fixture.path(name));
    };

    auto const folder = fixture.files.list(quoted("photos [2024]"));
    REQUIRE(folder);
    REQUIRE(folder->size() == 1);
    CHECK(folder->front().name == "a.jpg");

    auto const missing = fixture.files.list(quoted("none [1]"));
    REQUIRE_FALSE(missing);
    CHECK(missing.error().contains("none [1]"));
}

TEST_CASE("natives.Files.list.quoted.networkPaths")
{
    struct Row
    {
        std::string_view written;
        std::string_view path;
        bool isPattern = false;
    };

    for (auto const& [written, path, isPattern]: {
             Row { .written = R"(\\server\share)", .path = R"(\\server\share)" },
             Row {
                 .written = R"(\\server\share\*.txt)", .path = R"(\\server\share\*.txt)", .isPattern = true },
             // As Command.quote writes them.
             Row { .written = R"(\\\\server\\share)", .path = R"(\\server\share)" },
             Row { .written = R"(\\\\server\\share\\\*.txt)", .path = R"(\\server\share\*.txt)" },
             Row { .written = R"(\\\\server\\share\\a\[1\])", .path = R"(\\server\share\a[1])" },
         })
    {
        CAPTURE(written);
        auto const read = endo::commands::readListedPath(written, endo::commands::PathStyle::Windows);
        REQUIRE(read);
        CHECK(read->path == path);
        CHECK(static_cast<bool>(read->matches) == isPattern);
        if (read->matches)
            CHECK(read->matches("a.txt"));
    }
}

TEST_CASE("natives.Files.list.quoted.separatorHint")
{
    using endo::commands::PathStyle;
    auto const hint = [](std::string_view written) {
        auto const read = endo::commands::readListedPath(written, PathStyle::Windows);
        REQUIRE(read);
        return read->hint;
    };
    CHECK(hint(R"(dir\*.txt)").contains("use '/' between directories"));
    CHECK(hint("dir/*.txt").empty());
}

TEST_CASE("natives.Files.list.relativePath")
{
    // The files are in memory, so that the working directory of the test itself does not matter.
    auto const system = core::platform::testing::InMemoryFileSystem {};
    auto const workingDirectory = core::platform::testing::TestWorkingDirectory { "/work" };
    auto const entries = FakeEntries {};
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

TEST_CASE("natives.Files.list.troublesomeEntries")
{
    auto const system = core::platform::testing::InMemoryFileSystem {};
    auto const workingDirectory = core::platform::testing::TestWorkingDirectory { "/" };
    auto const entries = FakeEntries {};
    auto const files =
        natives::Files { { .files = system, .directory = workingDirectory, .entries = entries } };
    REQUIRE(system.writeFile("/d/gone", ""));
#if !defined(_WIN32)
    // Windows has no names in bytes.
    REQUIRE(system.writeFile("/d/x\xFF", ""));
    auto const list = files.list("/d");
    REQUIRE(list);
    REQUIRE(list->size() == 1);
    CHECK(list->front().name == "x\uFFFD");
#endif

    REQUIRE(system.writeFile("/d/locked", ""));
    auto const refused = files.list("/d");
    REQUIRE_FALSE(refused);
    CHECK(refused.error().contains("locked"));
}

TEST_CASE("natives.Files.readAll.brokenFile")
{
    auto const system = BrokenFileSystem {};
    auto const workingDirectory = core::platform::testing::TestWorkingDirectory { "/" };
    auto const entries = FakeEntries {};
    auto const files =
        natives::Files { { .files = system, .directory = workingDirectory, .entries = entries } };
    CHECK_FALSE(files.readAll("/file"));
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

TEST_CASE("natives.Files.without_a_working_directory")
{
    /// A directory that was deleted while it is the working directory.
    class Deleted final: public core::platform::WorkingDirectory
    {
      public:
        [[nodiscard]] std::expected<void, core::platform::PlatformError> changeDirectory(
            std::filesystem::path const& /*path*/) override
        {
            return {};
        }

        [[nodiscard]] std::filesystem::path currentDirectory() const override
        {
            throw std::filesystem::filesystem_error {
                "deleted", std::make_error_code(std::errc::no_such_file_or_directory)
            };
        }
    };

    auto const fixture = Fixture {};
    fixture.write("file", "text");
    auto const deleted = Deleted {};
    auto const files = natives::Files { { .files = fixture.system,
                                          .directory = deleted,
                                          .entries = *fixture.entries,
                                          .pathStyle = fixture.style } };

    // Each says why, and none lets the exception out.
    auto const reason = "cannot find the working directory"sv;
    auto const read = files.readAll("file");
    REQUIRE_FALSE(read);
    CHECK(read.error().starts_with("cannot read 'file': "));
    CHECK(read.error().contains(reason));
    auto const written = files.writeAll("file", "other");
    REQUIRE_FALSE(written);
    CHECK(written.error().contains(reason));
    auto const listed = files.list("*");
    REQUIRE_FALSE(listed);
    CHECK(listed.error().contains(reason));
    auto const removed = files.remove("file");
    REQUIRE_FALSE(removed);
    CHECK(removed.error().contains(reason));
    CHECK_FALSE(files.exists("file"));

    // An absolute path does not need it.
    CHECK(files.exists(fixture.path("file")));
    CHECK(files.readAll(fixture.path("file")) == "text");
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
    CHECK(files.remove(fixture.path("link/")));
    CHECK(files.exists(fixture.path("directory")));
    CHECK(files.remove(fixture.path("dangling")));
    CHECK(fixture.names("") == Names { "directory" });
}
