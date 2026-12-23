// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <initializer_list>
#include <string>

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
