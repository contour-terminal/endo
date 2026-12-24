// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>
#include <core/testing/ScopedTempDir.hpp>
#include <core/testing/ScopedWorkingDirectory.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <filesystem>
#include <initializer_list>
#include <set>
#include <string>
#include <system_error>
#include <tuple>
#include <vector>

#include <commands/TestServices.hpp>

using namespace endo::commands;
using namespace endo::commands::testing;

namespace
{

/// Creates empty files.
void createFiles(Services& services, std::initializer_list<char const*> paths)
{
    for (auto const* const path: paths)
        REQUIRE(services.files.writeFile(path, path).has_value());
}

} // namespace

TEST_CASE("rm -i and mv -i ask through the context", "[commands]")
{
    auto services = Services {};
    services.inputIsTerminal = true;
    createFiles(services, { "/a", "/b", "/c" });
    CHECK(runWith(services, { "rm", "-i", "/a", "/b", "/c" }, "yes\nn\n")
          == Outcome { .errors = "rm: remove file '/a'? rm: remove file '/b'? rm: remove file '/c'? " });
    CHECK_FALSE(services.files.exists("/a"));
    CHECK(services.files.exists("/b"));
    CHECK(services.files.exists("/c"));

    CHECK(runWith(services, { "mv", "-i", "/b", "/c" }, "n\n")
          == Outcome { .errors = "mv: overwrite '/c'? " });
    CHECK(services.files.exists("/b"));
    CHECK(runWith(services, { "mv", "-iv", "/b", "/c" }, "Y\n")
          == Outcome { .output = "'/b' -> '/c'\n", .errors = "mv: overwrite '/c'? " });
    CHECK(services.files.readFile("/c") == "/b");

    // Ctrl-C at the question.
    services.stop = [] {
        return true;
    };
    CHECK(runWith(services, { "rm", "-i", "/c" }).exitCode == 130);
    CHECK(services.files.exists("/c"));

    // Without a terminal nobody can answer.
    services.inputIsTerminal = false;
    CHECK(runWith(services, { "rm", "-i", "/c" }, "y\n").exitCode == 0);
    CHECK(services.files.exists("/c"));
}

TEST_CASE("File commands use the file system they are given", "[commands]")
{
    auto services = Services {};
    createFiles(services, { "/from/a", "/from/sub/b" });
    CHECK(runWith(services, { "cp", "-r", "/from", "/to" }) == Outcome {});
    CHECK(services.files.readFile("/to/sub/b") == "/from/sub/b");
    CHECK(runWith(services, { "rm", "-r", "/from" }) == Outcome {});
    CHECK_FALSE(services.files.exists("/from"));

    CHECK(runWith(services, { "mktemp", "-d" }).exitCode == 1); // There is no such directory yet.
    CHECK_FALSE(services.files.exists("/tmp-of-user"));
    REQUIRE(services.files.createDirectory("/tmp-of-user").has_value());
    auto const created = runWith(services, { "mktemp", "-d" });
    CHECK(created.output.starts_with("/tmp-of-user/tmp."));
    CHECK(services.files.isDirectory(created.output.substr(0, created.output.size() - 1)));

    services.stop = [] {
        return true;
    };
    CHECK(runWith(services, { "rm", "-r", "/to" }).exitCode == 130);
    CHECK(runWith(services, { "cp", "-r", "/to", "/again" }).exitCode == 130);
    CHECK(runWith(services, { "find", "/to" }).exitCode == 130);
    CHECK(runWith(services, { "grep", "-r", "x", "/to" }).exitCode == 130);
    CHECK(services.files.exists("/to/sub/b"));
}

TEST_CASE("File commands keep what they were not asked to remove", "[commands]")
{
    auto services = Services {};

    SECTION("mv -n with a name that differs only in case")
    {
        createFiles(services, { "/foo", "/Foo" });
        CHECK(runWith(services, { "mv", "-n", "/foo", "/Foo" }) == Outcome {});
        CHECK(services.files.readFile("/Foo") == "/Foo");
    }

    SECTION("rm -r of a link with a separator")
    {
        createFiles(services, { "/dir/a" });
        services.files.addSymlink("/link", "/dir");
        CHECK(runWith(services, { "rm", "-r", "/link/" })
              == Outcome { .exitCode = 1, .errors = "rm: cannot remove '/link/': Not a directory\n" });
        CHECK(services.files.exists("/dir/a"));
    }

    SECTION("cp of a directory into itself")
    {
        createFiles(services, { "/a/x" });
        CHECK(runWith(services, { "cp", "-r", "/a", "/a/b" })
              == Outcome { .exitCode = 1,
                           .errors = "cp: cannot copy a directory, '/a', into itself, '/a/b'\n" });
        CHECK_FALSE(services.files.exists("/a/b"));
    }

    SECTION("mv of a directory with a separator")
    {
        createFiles(services, { "/foo/x", "/dir/y" });
        CHECK(runWith(services, { "mv", "/foo/", "/dir" }) == Outcome {});
        CHECK(services.files.readFile("/dir/foo/x") == "/foo/x");
        CHECK(services.files.exists("/dir/y"));
    }

    SECTION("cp to a directory that vanishes")
    {
        createFiles(services, { "/from/a", "/b", "/dir/x" });
        // Asked while /from is copied.
        services.stop = [&services] {
            std::ignore = services.files.removeAll("/dir");
            return false;
        };
        std::ignore = runWith(services, { "cp", "-r", "/from", "/b", "/dir" });
        CHECK_FALSE(services.files.isRegularFile("/dir"));
    }
}

TEST_CASE("ln -f removes nothing before the link is there", "[commands]")
{
    auto const directory = core::testing::ScopedTempDir { "endo-commands" };
    auto const path = [&](char const* name) {
        return (directory.path() / name).string();
    };
    auto& files = core::platform::NativeFileSystem::instance();
    REQUIRE(files.writeFile(path("a"), "a").has_value());
    REQUIRE(files.writeFile(path("b"), "b").has_value());
    REQUIRE(files.createDirectories(path("dir/a")).has_value());

    auto services = Services {};
    CHECK(runWith(services, { "ln", "-f", path("missing"), path("b") }).exitCode == 1);
    CHECK(files.readFile(path("b")) == "b");
    CHECK(runWith(services, { "ln", "-f", path("a"), path("a") }).exitCode == 1);
    CHECK(files.readFile(path("a")) == "a");
    CHECK(runWith(services, { "ln", "-f", path("a") + "/", path("dir") }).exitCode == 1);
    CHECK(files.isDirectory(path("dir/a")));

    CHECK(runWith(services, { "ln", "-f", path("a"), path("b") }) == Outcome {});
    CHECK(files.readFile(path("b")) == "a");
    // Nothing temporary is left.
    CHECK(files.listDirectory(directory.path()).value().size() == 3);
}

TEST_CASE("cp -r with relative paths and links", "[commands]")
{
    auto const directory = core::testing::ScopedTempDir { "endo-commands" };
    auto const current = core::testing::ScopedWorkingDirectory { directory.path() };
    auto& files = core::platform::NativeFileSystem::instance();
    REQUIRE(files.createDirectories("from/sub").has_value());
    REQUIRE(files.writeFile("from/sub/file", "text").has_value());

    auto services = Services {};
    services.fileSystem = &files;
    std::ignore = services.workingDirectory.changeDirectory(std::filesystem::current_path());
    CHECK(runWith(services, { "cp", "-r", ".", "backup" }).exitCode == 1);
    CHECK_FALSE(files.exists("backup"));

    auto error = std::error_code {};
    std::filesystem::create_directory_symlink("sub", "from/link", error);
    if (error)
        SKIP("cannot create links here");
    std::filesystem::create_symlink("sub/file", "from/fileLink", error);
    CHECK(runWith(services, { "cp", "-r", "from", "to" }) == Outcome {});
    CHECK(files.isSymlink("to/link"));
    CHECK(files.readFile("to/link/file") == "text");
    CHECK(files.isSymlink("to/fileLink"));
    // A link that is named is followed, also with -r.
    CHECK(runWith(services, { "cp", "-r", "from/link", "backup" }) == Outcome {});
    CHECK_FALSE(files.isSymlink("backup"));
    CHECK(files.readFile("backup/file") == "text");
    CHECK(runWith(services, { "cp", "from/fileLink", "copy" }) == Outcome {});
    CHECK_FALSE(files.isSymlink("copy"));
}

TEST_CASE("cp -r into a directory", "[commands]")
{
    auto const directory = core::testing::ScopedTempDir { "endo-commands" };
    auto const current = core::testing::ScopedWorkingDirectory { directory.path() };
    auto& files = core::platform::NativeFileSystem::instance();
    REQUIRE(files.createDirectories("from/sub").has_value());
    REQUIRE(files.createDirectories("to").has_value());
    REQUIRE(files.writeFile("from/file", "text").has_value());

    struct Row
    {
        std::string source;
        std::string copy; ///< Where the file is afterwards.
    };

    auto const row = GENERATE(Row { .source = "from", .copy = "to/from/file" },
                              Row { .source = "from/", .copy = "to/from/file" },
                              Row { .source = "from//", .copy = "to/from/file" },
                              Row { .source = "from/.", .copy = "to/file" },
                              // Not to/.., which is where the source is.
                              Row { .source = "from/sub/..", .copy = "to/file" });
    CAPTURE(row.source);
    auto services = Services {};
    services.fileSystem = &files;
    CHECK(runWith(services, { "cp", "-r", row.source, "to" }) == Outcome {});
    CHECK(files.readFile(row.copy) == "text");
    CHECK(std::ranges::distance(std::filesystem::directory_iterator { directory.path() }) == 2);
    CHECK(files.exists("to/file") != files.exists("to/from"));
}

TEST_CASE("cp -r does not replace a file by a link to it", "[commands]")
{
    auto const directory = core::testing::ScopedTempDir { "endo-commands" };
    auto const current = core::testing::ScopedWorkingDirectory { directory.path() };
    auto& files = core::platform::NativeFileSystem::instance();
    REQUIRE(files.createDirectories("home").has_value());
    REQUIRE(files.createDirectories("dotfiles").has_value());
    REQUIRE(files.writeFile("dotfiles/.vimrc", "text").has_value());
    REQUIRE(files.writeFile("home/other", "other").has_value());
    auto error = std::error_code {};
    std::filesystem::create_symlink("../dotfiles/.vimrc", "home/.vimrc", error);
    if (error)
        SKIP("cannot create links here");

    auto services = Services {};
    services.fileSystem = &files;
    CHECK(runWith(services, { "cp", "-r", "home/.", "dotfiles" }).exitCode == 1);
    CHECK_FALSE(files.isSymlink("dotfiles/.vimrc"));
    CHECK(files.readFile("dotfiles/.vimrc") == "text");
    CHECK(files.readFile("dotfiles/other") == "other");
}

TEST_CASE("mv to another file system keeps links", "[commands]")
{
    auto const directory = core::testing::ScopedTempDir { "endo-commands" };
    auto files = core::platform::NativeFileSystem { [](auto const&, auto const&, std::error_code& error) {
        error = std::make_error_code(std::errc::cross_device_link);
    } };
    auto const from = directory.path() / "from";
    auto const to = directory.path() / "to";
    REQUIRE(files.createDirectories(from / "sub").has_value());
    REQUIRE(files.writeFile(from / "sub/file", "text").has_value());
    auto error = std::error_code {};
    std::filesystem::create_directory_symlink("sub", from / "link", error);
    if (error)
        SKIP("cannot create links here");

    auto services = Services {};
    services.fileSystem = &files;
    CHECK(runWith(services, { "mv", from.string(), to.string() }) == Outcome {});
    CHECK(files.isSymlink(to / "link"));
    CHECK(files.readFile(to / "link/file") == "text");
    CHECK_FALSE(files.exists(from));
}

TEST_CASE("find ends when nobody reads", "[commands]")
{
    auto services = Services {};
    createFiles(services, { "/x/a", "/x/b" });
    auto const output = newPipe();
    output->closeReader();
    CHECK(services.run({ "find", "/x" },
                       core::platform::InvalidHandle,
                       output->writer(),
                       core::platform::standardError())
          == std::pair { 0, endo::platform::WriteResult::Closed });
}

TEST_CASE("rm removes what it is told to", "[commands]")
{
    auto services = Services {};
    createFiles(services, { "/t/file", "/t/-weird", "/t/tree/inner/f", "/t/loud/sub/file" });
    REQUIRE(services.files.createDirectory("/t/empty").has_value());

    CHECK(runWith(services, { "rm", "/t/file" }) == Outcome {});
    CHECK_FALSE(services.files.exists("/t/file"));
    CHECK(runWith(services, { "rm", "/t/file" }).exitCode == 1);
    CHECK(runWith(services, { "rm", "-f", "/t/file" }) == Outcome {});

    CHECK(runWith(services, { "rm", "/t/empty" }).exitCode == 1);
    CHECK(runWith(services, { "rm", "-d", "/t/empty" }) == Outcome {});
    CHECK_FALSE(services.files.exists("/t/empty"));

    CHECK(runWith(services, { "rm", "-rf", "/t/tree" }) == Outcome {});
    CHECK_FALSE(services.files.exists("/t/tree"));

    CHECK(runWith(services, { "rm", "--", "/t/-weird" }) == Outcome {});
    CHECK_FALSE(services.files.exists("/t/-weird"));

    auto const verbose = runWith(services, { "rm", "-vr", "/t/loud" });
    CHECK(verbose.exitCode == 0);
    CHECK(std::ranges::count(verbose.output, '\n') == 3);
    CHECK(verbose.output.contains("file"));
    CHECK(verbose.output.contains("sub"));

    for (auto const* const path: { "/", ".", ".." })
    {
        CAPTURE(path);
        CHECK(runWith(services, { "rm", "-rf", path }).exitCode == 1);
    }

    auto const help = runWith(services, { "rm", "--help" });
    CHECK(help.exitCode == 0);
    for (auto const* const text: { "# rm", "--force", "--recursive" })
        CHECK(help.output.contains(text));
}

TEST_CASE("mkdir creates directories", "[commands]")
{
    auto services = Services {};
    REQUIRE(services.files.createDirectory("/t").has_value());

    CHECK(runWith(services, { "mkdir", "/t/a" }) == Outcome {});
    CHECK(services.files.isDirectory("/t/a"));
    CHECK(runWith(services, { "mkdir", "/t/a" }).exitCode == 1);
    CHECK(runWith(services, { "mkdir", "-p", "/t/a" }) == Outcome {});
    CHECK(runWith(services, { "mkdir", "-p", "/t/b/c/d" }) == Outcome {});
    CHECK(services.files.isDirectory("/t/b/c/d"));
    CHECK(runWith(services, { "mkdir", "--parents", "/t/x/y" }) == Outcome {});
    CHECK(services.files.isDirectory("/t/x/y"));
    CHECK(runWith(services, { "mkdir" }).exitCode == 1);

    auto const verbose = runWith(services, { "mkdir", "-v", "/t/loud" });
    CHECK(verbose.output.contains("created directory"));
    auto const combined = runWith(services, { "mkdir", "-pv", "/t/e/f" });
    CHECK(combined.output.contains("created directory"));
    CHECK(services.files.isDirectory("/t/e/f"));

    CHECK(runWith(services, { "mkdir", "--", "/t/-weird" }) == Outcome {});
    CHECK(services.files.isDirectory("/t/-weird"));
    CHECK(runWith(services, { "mkdir", "/t/one", "/t/two", "/t/three" }) == Outcome {});
    CHECK(services.files.isDirectory("/t/three"));

    auto const help = runWith(services, { "mkdir", "--help" });
    CHECK(help.exitCode == 0);
    CHECK(help.output.contains("# mkdir"));
    CHECK(help.output.contains("--parents"));
}

TEST_CASE("Commands that change files refuse unknown options", "[commands]")
{
    // `touch`, `ln` and `tee` work with the real files.
    auto const directory = core::testing::ScopedTempDir { "endo_options" };
    auto const workingDirectory = core::testing::ScopedWorkingDirectory { directory.path() };
    auto files = core::platform::NativeFileSystem {};
    REQUIRE(files.writeFile("a", "text").has_value());
    auto services = Services {};
    services.fileSystem = &files;

    for (auto const& arguments: std::vector<Arguments> {
             { "mkdir", "-m", "700", "made" },
             { "touch", "-t", "202601010000", "stamped" },
             { "cp", "-p", "a", "b" },
             { "ln", "-sfT", "a", "b" },
             { "ln", "--force", "a", "b" },
             { "mv", "a", "b", "--backup" },
             { "rm", "a", "-P" },
             { "rm", "-fq", "a" },
             { "tee", "-i", "b" },
             { "mktemp", "-t", "b" },
         })
    {
        CAPTURE(arguments);
        auto const refused = runWith(services, arguments);
        CHECK(refused.exitCode == 1);
        CHECK(refused.errors.contains(": unknown option '-"));
        CHECK(refused.errors.contains("write \"" + arguments.front() + "\" in quotes"));
        auto const left = std::filesystem::directory_iterator { "." };
        CHECK(std::ranges::distance(left) == 1);
        CHECK(files.readFile("a") == "text");
    }

    // Behind `--` everything is a name.
    CHECK(runWith(services, { "touch", "--", "-t" }) == Outcome {});
    CHECK(files.exists("-t"));
    CHECK(runWith(services, { "rm", "--", "-t" }) == Outcome {});
    CHECK_FALSE(files.exists("-t"));
}

TEST_CASE("cp copies files and refuses what it cannot", "[commands]")
{
    auto services = Services {};
    createFiles(services, { "/t/source", "/t/other", "/t/-weird", "/t/dir/kept" });

    CHECK(runWith(services, { "cp", "/t/source", "/t/copy" }) == Outcome {});
    CHECK(services.files.readFile("/t/copy") == "/t/source");
    CHECK(runWith(services, { "cp", "/t/other", "/t/copy" }) == Outcome {});
    CHECK(services.files.readFile("/t/copy") == "/t/other");
    CHECK(runWith(services, { "cp", "-n", "/t/source", "/t/copy" }) == Outcome {});
    CHECK(services.files.readFile("/t/copy") == "/t/other");
    CHECK(runWith(services, { "cp", "-f", "/t/source", "/t/copy" }) == Outcome {});
    CHECK(services.files.readFile("/t/copy") == "/t/source");
    CHECK(runWith(services, { "cp", "-v", "/t/source", "/t/loud" }).output.contains("->"));
    CHECK(runWith(services, { "cp", "-rv", "/t/dir", "/t/dir2" }).output.contains("->"));
    CHECK(services.files.exists("/t/dir2/kept"));
    CHECK(runWith(services, { "cp", "--", "/t/-weird", "/t/plain" }) == Outcome {});
    CHECK(services.files.readFile("/t/plain") == "/t/-weird");
    CHECK(runWith(services, { "cp", "/t/source", "/t/other", "/t/dir" }) == Outcome {});
    CHECK(services.files.exists("/t/dir/source"));
    CHECK(services.files.exists("/t/dir/other"));

    for (auto const& arguments: std::initializer_list<Arguments> {
             { "cp" },
             { "cp", "/t/source" },
             { "cp", "/t/none", "/t/to" },
             { "cp", "/t/dir", "/t/to" },
             { "cp", "/t/source", "/t/other", "/t/copy" },
         })
    {
        CAPTURE(arguments);
        auto const refused = runWith(services, arguments);
        CHECK(refused.exitCode == 1);
        CHECK(refused.errors.starts_with("cp: "));
    }

    auto const help = runWith(services, { "cp", "--help" });
    CHECK(help.exitCode == 0);
    CHECK(help.output.contains("# cp"));
    CHECK(help.output.contains("--recursive"));
}

TEST_CASE("mv moves files and refuses what it cannot", "[commands]")
{
    auto services = Services {};
    createFiles(services, { "/t/source", "/t/in", "/t/-dash", "/t/a", "/t/b", "/t/file" });
    REQUIRE(services.files.createDirectory("/t/sub").has_value());
    REQUIRE(services.files.createDirectory("/t/target").has_value());

    CHECK(runWith(services, { "mv", "/t/source", "/t/dest" }) == Outcome {});
    CHECK_FALSE(services.files.exists("/t/source"));
    CHECK(services.files.readFile("/t/dest") == "/t/source");
    CHECK(runWith(services, { "mv", "/t/in", "/t/sub" }) == Outcome {});
    CHECK(services.files.readFile("/t/sub/in") == "/t/in");
    CHECK(runWith(services, { "mv", "--", "/t/-dash", "/t/plain" }) == Outcome {});
    CHECK(services.files.readFile("/t/plain") == "/t/-dash");
    CHECK(runWith(services, { "mv", "/t/a", "/t/b", "/t/target" }) == Outcome {});
    CHECK(services.files.exists("/t/target/a"));
    CHECK(services.files.exists("/t/target/b"));

    for (auto const& arguments: std::initializer_list<Arguments> {
             { "mv" },
             { "mv", "/t/file" },
             { "mv", "/t/none", "/t/to" },
             { "mv", "/t/file", "/t/dest", "/t/plain" },
         })
    {
        CAPTURE(arguments);
        auto const refused = runWith(services, arguments);
        CHECK(refused.exitCode == 1);
        CHECK(refused.errors.starts_with("mv: "));
    }

    auto const help = runWith(services, { "mv", "--help" });
    CHECK(help.exitCode == 0);
    CHECK(help.output.contains("# mv"));
    CHECK(help.output.contains("--no-clobber"));
}

TEST_CASE("mv changes only the case of a name", "[commands]")
{
    auto const directory = core::testing::ScopedTempDir { "endo-commands" };
    auto& files = core::platform::NativeFileSystem::instance();
    REQUIRE(files.createDirectories(directory.path() / "foo").has_value());
    REQUIRE(files.writeFile(directory.path() / "foo/keep", "data").has_value());
    REQUIRE(files.writeFile(directory.path() / "readme", "hello").has_value());
    // The names as the disk has them; the file system may not tell the cases apart.
    auto const names = [&] {
        auto result = std::set<std::string> {};
        for (auto const& entry: std::filesystem::directory_iterator { directory.path() })
            result.insert(entry.path().filename().string());
        return result;
    };
    auto services = Services {};
    services.fileSystem = &files;

    CHECK(
        runWith(services, { "mv", (directory.path() / "foo").string(), (directory.path() / "Foo").string() })
        == Outcome {});
    CHECK(runWith(services,
                  { "mv", (directory.path() / "readme").string(), (directory.path() / "README").string() })
          == Outcome {});
    CHECK(names() == std::set<std::string> { "Foo", "README" });
    CHECK(files.readFile(directory.path() / "Foo/keep") == "data");
    CHECK(files.readFile(directory.path() / "README") == "hello");
}

TEST_CASE("find selects entries of a tree", "[commands]")
{
    auto services = Services {};
    createFiles(services, { "/x/top.cpp", "/x/obj.o", "/x/a/mid.hpp", "/x/a/b/deep.txt" });

    struct Row
    {
        Arguments arguments;
        std::vector<std::string_view> found;
        std::vector<std::string_view> left;
    };

    for (auto const& [arguments, found, left]: std::initializer_list<Row> {
             { .arguments = { "find", "/x" }, .found = { "top.cpp", "deep.txt", "/x/a/b\n" }, .left = {} },
             { .arguments = { "find", "/x", "-name", "*.cpp" }, .found = { "top.cpp" }, .left = { "obj.o" } },
             { .arguments = { "find", "/x", "-type", "f" }, .found = { "mid.hpp" }, .left = { "/x/a\n" } },
             { .arguments = { "find", "/x", "-type", "d" }, .found = { "/x/a\n" }, .left = { "mid.hpp" } },
             { .arguments = { "find", "/x", "-maxdepth", "1" },
               .found = { "top.cpp" },
               .left = { "deep.txt" } },
             { .arguments = { "find", "/x", "(", "-name", "*.cpp", "-o", "-name", "*.hpp", ")" },
               .found = { "top.cpp", "mid.hpp" },
               .left = { "obj.o", "deep.txt" } },
             { .arguments = { "find", "/x", "-type", "f", "-not", "-name", "*.o" },
               .found = { "top.cpp" },
               .left = { "obj.o" } },
             { .arguments = { "find", "/x", "-name", "*.none" }, .found = {}, .left = { "/x" } },
         })
    {
        CAPTURE(arguments);
        auto const outcome = runWith(services, arguments);
        CHECK(outcome.exitCode == 0);
        for (auto const text: found)
            CHECK(outcome.output.contains(text));
        for (auto const text: left)
            CHECK_FALSE(outcome.output.contains(text));
    }

    auto const nullSeparated = runWith(services, { "find", "/x", "-name", "*.txt", "-print0" });
    CHECK(nullSeparated.output == std::string("/x/a/b/deep.txt") + '\0');

    REQUIRE(services.files.createDirectory("/x/emptydir").has_value());
    REQUIRE(services.files.writeFile("/x/empty", "").has_value());
    auto const empty = runWith(services, { "find", "/x", "-empty" });
    CHECK(empty.output.contains("/x/emptydir\n"));
    CHECK(empty.output.contains("/x/empty\n"));
    CHECK_FALSE(empty.output.contains("top.cpp"));
}

TEST_CASE("find -empty does not follow links", "[commands]")
{
    auto const directory = core::testing::ScopedTempDir { "endo-commands" };
    auto const current = core::testing::ScopedWorkingDirectory { directory.path() };
    auto& files = core::platform::NativeFileSystem::instance();
    REQUIRE(files.createDirectories("emptydir").has_value());
    REQUIRE(files.writeFile("nothing", "").has_value());
    auto error = std::error_code {};
    std::filesystem::create_directory_symlink("emptydir", "to-directory", error);
    if (error)
        SKIP("cannot create links here");
    std::filesystem::create_symlink("nothing", "to-file", error);
    REQUIRE_FALSE(error);
    auto services = Services {};
    services.fileSystem = &files;

    auto const found = runWith(services, { "find", ".", "-empty" });
    CHECK(found.output.contains("emptydir"));
    CHECK(found.output.contains("nothing"));
    CHECK_FALSE(found.output.contains("to-directory"));
    CHECK_FALSE(found.output.contains("to-file"));
}

TEST_CASE("A command that reports a file that is not there ends with a code other than 0", "[commands]")
{
    auto services = Services {};
    createFiles(services, { "/there" });
    for (auto const& words: std::vector<Arguments> {
             { "cat", "/missing" },
             { "cat", "/there", "/missing" },
             { "cp", "/missing", "/to" },
             { "cut", "-c", "1", "/missing" },
             { "find", "/missing" },
             { "find", "/there", "/missing" },
             { "find", "/missing", "/there" },
             { "grep", "x", "/missing" },
             { "head", "/missing" },
             { "ls", "/missing" },
             { "mv", "/missing", "/to" },
             { "rm", "/missing" },
             { "sort", "/missing" },
             { "tail", "/missing" },
             { "uniq", "/missing" },
             { "wc", "/missing" },
         })
    {
        CAPTURE(words);
        auto const result = runWith(services, words);
        CHECK(result.errors.contains("/missing"));
        CHECK(result.exitCode != 0);
    }
    // What is there is found all the same.
    CHECK(runWith(services, { "find", "/missing", "/there" }).output == "/there\n");
}
