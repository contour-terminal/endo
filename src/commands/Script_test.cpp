// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <expected>
#include <filesystem>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>

#include <commands/Patterns.hpp>
#include <commands/TestServices.hpp>
#include <commands/Words.hpp>

using namespace endo::commands;
using namespace endo::commands::testing;
using endo::platform::WriteResult;

TEST_CASE("The table has exactly the commands of the catalogue", "[commands]")
{
    constexpr auto Catalogue = std::to_array<std::string_view>(
        { "basename", "cal",  "cat",   "cd",    "clip",     "cp",    "cut",     "date",  "dirname",
          "echo",     "find", "grep",  "head",  "hostname", "kill",  "ln",      "ls",    "mkdir",
          "mktemp",   "mv",   "nproc", "pgrep", "pidof",    "pkill", "ps",      "pwd",   "read",
          "realpath", "rm",   "sleep", "sort",  "tail",     "tee",   "timeout", "touch", "tr",
          "uname",    "uniq", "wc",    "which", "whoami" });
    CHECK(std::ranges::equal(commandTable(), Catalogue, {}, &CommandDescription::name));
}

TEST_CASE("Words turn into calls", "[commands]")
{
    auto const services = Services {};
    CHECK(quote("a*[b]?\\") == "a\\*\\[b\\]\\?\\\\");
    CHECK(endLine("").empty());
    CHECK(endLine("a") == "a\n");
    CHECK(endLine("a\n") == "a\n");
    CHECK(home("", services.environment, services.system) == "~");
    CHECK(home("user", services.environment, services.system) == "/home/user");
    CHECK(home("bob", services.environment, services.system) == "~bob");
}

TEST_CASE("cd changes the directory and its variables", "[commands]")
{
    auto services = Services {};
    auto const go = [&services](Arguments const& arguments) {
        auto const outcome = runWith(services, arguments);
        CHECK(outcome == Outcome {});
        CHECK(services.environment.get("PWD") == services.workingDirectory.currentDirectory().string());
        return services.environment.get("PWD").value_or("");
    };
    CHECK(runWith(services, { "cd", "-" }) == Outcome { .exitCode = 1, .errors = "cd: OLDPWD not set\n" });
    // Inherited, but not where this process is.
    REQUIRE(services.environment.set("PWD", "/elsewhere").has_value());
    CHECK(go({ "cd", "/a" }) == "/a");
    CHECK(services.environment.get("OLDPWD") == "/home/testuser");
    CHECK(go({ "cd", "b" }) == "/a/b");
    CHECK(go({ "cd", "-" }) == "/a");
    CHECK(go({ "cd", "-" }) == "/a/b");

    CHECK(runWith(services, { "cd" }) == Outcome { .exitCode = 1, .errors = "cd: HOME not set\n" });
    REQUIRE(services.environment.set("HOME", "/home/user").has_value());
    CHECK(go({ "cd" }) == "/home/user");

    services.workingDirectory.addValidPath("/there");
    CHECK(runWith(services, { "cd", "/not-there" }).exitCode == 1);
    CHECK(services.environment.get("PWD") == "/home/user");
}

TEST_CASE("cd says more about a folder that is not there", "[commands]")
{
    auto services = Services {};
    services.files.addFile("/file", "");
    services.workingDirectory.addValidPath("/there");
    auto const asked = [&services](std::string const& folder) {
        return runWith(services, { "cd", folder }).errors;
    };
    CHECK_FALSE(asked("/thre").contains("did you mean"));

    services.explainMissingFolder = [](std::string_view folder) {
        return std::format(", got {}", folder);
    };
    CHECK(asked("/thre").ends_with(", got /thre\n"));
    // Nothing is missing here, there is another reason.
    CHECK_FALSE(asked("/file").contains("got"));
}

TEST_CASE("cd exports its variables", "[commands]")
{
    /// Notes what is exported.
    class Exports final: public core::platform::ProcessEnvironment
    {
      public:
        using Result = std::expected<void, core::platform::PlatformError>;

        [[nodiscard]] std::optional<std::string> get(std::string_view name) const override
        {
            return _values.get(name);
        }

        [[nodiscard]] Result set(std::string_view name, std::string_view value) override
        {
            return _values.set(name, value);
        }

        [[nodiscard]] Result unset(std::string_view name) override { return _values.unset(name); }

        [[nodiscard]] Result exportVariable(std::string_view name) override
        {
            exported.emplace(name);
            return {};
        }

        [[nodiscard]] std::vector<std::string> keys() const override { return _values.keys(); }

        std::set<std::string> exported;

      private:
        core::platform::testing::TestProcessEnvironment _values;
    };

    auto variables = Exports {};
    auto services = Services {};
    services.variablesToChange = &variables;
    CHECK(runWith(services, { "cd", "/a" }) == Outcome {});
    CHECK(variables.exported == std::set<std::string> { "OLDPWD", "PWD" });
}

TEST_CASE("read takes only one line", "[commands]")
{
    auto services = Services {};
    auto const read = [&services](core::platform::NativeHandle input) {
        auto const output = newPipe();
        auto const exitCode =
            services.run({ "read" }, input, output->writer(), core::platform::standardError()).first;
        output->closeWriter();
        return std::pair { exitCode, readAll(*output) };
    };
    auto const checkLines = [&read](core::platform::NativeHandle input) {
        CHECK(read(input) == std::pair { 0, std::string { "one\n" } });
        CHECK(read(input) == std::pair { 0, std::string { "\n" } });
        CHECK(read(input) == std::pair { 0, std::string { "three" } });
        CHECK(read(input) == std::pair { 1, std::string {} });
    };

    SECTION("from a pipe")
    {
        auto const pipe = newPipe();
        REQUIRE(endo::platform::writeAll(pipe->writer(), "one\n\nthree") == WriteResult::Complete);
        pipe->closeWriter();
        checkLines(pipe->reader());
    }

    SECTION("from a file")
    {
        auto const directory = core::testing::ScopedTempDir { "endo-commands" };
        auto const path = directory.path() / "file";
        REQUIRE(core::platform::NativeFileSystem::instance().writeFile(path, "one\n\nthree").has_value());
        auto const input = nativeProcesses().openFile(path, O_RDONLY);
        REQUIRE(input.has_value());
        checkLines(*input);
        nativeProcesses().closeHandle(*input);
    }

    SECTION("but not into a variable")
    {
        CHECK(runWith(services, { "read", "name" }).exitCode == 1);
    }
}

TEST_CASE("ls, ps and which", "[commands]")
{
    auto services = Services {};
    for (auto const* const path: { "/d/b", "/d/.hidden", "/d/B", "/d/a/x", "/bin/tool", "/usr/tool" })
        REQUIRE(services.files.writeFile(path, "").has_value());
    CHECK(runWith(services, { "ls", "/d" }) == Outcome { .output = ".hidden\nB\na\nb\n" });
    CHECK(runWith(services, { "ls", "/d/b", "/none", "/d/a" })
          == Outcome { .exitCode = 1,
                       .output = "/d/b\n/d/a/x\n",
                       .errors = "ls: /none: No such file or directory\n" });

    services.processList.setProcesses(
        { { .pid = 7, .ppid = 1, .user = "user", .cpuPercent = 1.25, .memKb = 300, .command = "endo" },
          { .pid = 1234,
            .ppid = 7,
            .user = "me",
            .cpuPercent = 0,
            .memKb = 5,
            .command = "a\x1B[2J\xC2\x9B\xFF b" } });
    CHECK(runWith(services, { "ps" })
          == Outcome { .output = " PID PPID USER %CPU  MEM COMMAND\n"
                                 "   7    1 user  1.2 300K endo\n"
                                 "1234    7 me    0.0   5K a?[2J?\uFFFD b\n" });

    for (auto const* const path: { "/bin/tool", "/usr/tool" })
        REQUIRE(services.files.setPermissions(path, std::filesystem::perms::all).has_value());
#if defined(_WIN32)
    constexpr auto Path = "/bin;/usr";
#else
    constexpr auto Path = "/bin:/usr";
#endif
    REQUIRE(services.environment.set("PATH", Path).has_value());
    REQUIRE(services.environment.set("PATHEXT", ".EXE").has_value());
    CHECK(runWith(services, { "which", "none" }).exitCode == 1);
#if !defined(_WIN32) // There, programs need an ending.
    CHECK(runWith(services, { "which", "tool" }) == Outcome { .output = "/bin/tool\n" });
    CHECK(runWith(services, { "which", "-a", "tool" }) == Outcome { .output = "/bin/tool\n/usr/tool\n" });
#endif

    for (auto const* const command: { "ls", "ps", "which" })
    {
        auto const refused = runWith(services, { command, "-x" });
        CHECK(refused.exitCode == 1);
        CHECK(refused.output.empty());
        CHECK(refused.errors.contains("'-x'"));
        CHECK(refused.errors.contains("write \"" + std::string { command } + "\" in quotes"));
    }
}

TEST_CASE("which with several names and options", "[commands]")
{
    auto services = Services {};
    for (auto const* const path: { "/bin/one", "/bin/two" })
    {
        REQUIRE(services.files.writeFile(path, "").has_value());
        REQUIRE(services.files.setPermissions(path, std::filesystem::perms::all).has_value());
    }
    REQUIRE(services.environment.set("PATH", "/bin").has_value());
    REQUIRE(services.environment.set("PATHEXT", ".EXE").has_value());

    auto const help = runWith(services, { "which" });
    CHECK(help.exitCode == 0);
    CHECK(help.output.contains("# which"));
    auto const longHelp = runWith(services, { "which", "--help" });
    CHECK(longHelp.exitCode == 0);
    for (auto const* const text: { "## Usage", "--all", "--read-alias", "--help", "## Exit Status" })
    {
        CAPTURE(text);
        CHECK(longHelp.output.contains(text));
    }

#if !defined(_WIN32) // There, programs need an ending.
    CHECK(runWith(services, { "which", "one", "two" }) == Outcome { .output = "/bin/one\n/bin/two\n" });
    auto const mixed = runWith(services, { "which", "one", "none" });
    CHECK(mixed.exitCode == 1);
    CHECK(mixed.output == "/bin/one\n");
    CHECK(runWith(services, { "which", "--", "one" }) == Outcome { .output = "/bin/one\n" });
    CHECK(runWith(services, { "which", "-ai", "one" }).exitCode == 0);
    auto const alias = runWith(services, { "which", "-i", "one" });
    CHECK(alias.exitCode == 0);
    CHECK(alias.output == "/bin/one\n");
    CHECK(alias.errors.contains("--read-alias"));
#endif
    CHECK(runWith(services, { "which", "-x", "--", "one" }).exitCode == 1);
}

TEST_CASE("read has help and refuses options", "[commands]")
{
    auto services = Services {};
    auto const help = runWith(services, { "read", "--help" });
    CHECK(help.exitCode == 0);
    CHECK(help.output.contains("# read"));

    auto const refused = runWith(services, { "read", "--invalid-option" });
    CHECK(refused.exitCode == 1);
    CHECK(refused.errors.contains("'--invalid-option'"));
}

#if defined(_WIN32)
TEST_CASE("The home directory is HOME, else USERPROFILE, on Windows", "[commands]")
{
    auto const& system = endo::platform::nativeSystemInformation();
    auto environment =
        core::platform::testing::TestProcessEnvironment { { { "USERPROFILE", R"(C:\Users\me)" } } };
    CHECK(system.homeDirectory({}, environment) == R"(C:\Users\me)");
    REQUIRE(environment.set("HOME", R"(D:\me)"));
    CHECK(system.homeDirectory({}, environment) == R"(D:\me)");
}

TEST_CASE("The home directory of another user is beside the profile on Windows", "[commands]")
{
    auto const users = core::testing::ScopedTempDir { "endo_users" };
    std::filesystem::create_directory(users / "me");
    std::filesystem::create_directory(users / "other");
    auto const environment =
        core::platform::testing::TestProcessEnvironment { { { "HOME", R"(D:\me)" },
                                                            { "USERPROFILE", (users / "me").string() } } };
    auto const& system = endo::platform::nativeSystemInformation();
    CHECK(system.homeDirectory("other", environment) == (users / "other").string());
    CHECK_FALSE(system.homeDirectory("nobody", environment));
}
#endif
