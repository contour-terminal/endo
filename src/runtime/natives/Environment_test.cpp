// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/natives/Environment.hpp>
#include <runtime/natives/SystemText.hpp>

using namespace endo::runtime;
using namespace std::string_view_literals;
using core::platform::PlatformError;

namespace
{

/// Variables and files that only the test sees.
struct Fixture
{
    core::platform::testing::TestProcessEnvironment variables;
    core::platform::testing::InMemoryFileSystem files;
    natives::Environment environment { variables, files, {} };

    /// Makes a file.
    void addFile(std::string_view path, std::filesystem::perms permissions) const
    {
        REQUIRE(files.writeFile(path, ""));
        REQUIRE(files.setPermissions(path, permissions));
    }
};

/// The text of the path of a program in a directory, which Windows writes with a `\`.
std::string programIn(std::string_view directory, std::string_view name)
{
    return natives::fromSystemPath(std::filesystem::path { directory } / name);
}

constexpr auto Executable = std::filesystem::perms { 0755 };
constexpr auto Ordinary = std::filesystem::perms { 0644 };

} // namespace

TEST_CASE("natives.Environment.get")
{
    auto fixture = Fixture {};
    REQUIRE(fixture.variables.set("EMPTY", ""));
    // Half of a character, and one whole.
    REQUIRE(fixture.variables.set("WRONG", "a\xE2\x82z\xC3\xA4"));

    CHECK(fixture.environment.get("EMPTY") == "");
    CHECK(fixture.environment.get("MISSING") == std::nullopt);
    CHECK(fixture.environment.get("") == std::nullopt);
    CHECK(fixture.environment.get("WRONG") == "a\uFFFD\uFFFDz\u00E4");
}

TEST_CASE("natives.Environment.set")
{
    auto fixture = Fixture {};
    CHECK(fixture.environment.set("NAME", "value"));
    CHECK(fixture.environment.get("NAME") == "value");

    CHECK_FALSE(fixture.environment.set("", "value"));
    CHECK_FALSE(fixture.environment.set("A=B", "value"));
    CHECK_FALSE(fixture.environment.set("A\0B"sv, "value"));
    CHECK_FALSE(fixture.environment.set("NAME", "a\0b"sv));
    CHECK(fixture.environment.get("NAME") == "value");
}

TEST_CASE("natives.Environment.set.exportFails")
{
    /// Variables that cannot be exported.
    class Unexportable final: public core::platform::ProcessEnvironment
    {
      public:
        [[nodiscard]] std::optional<std::string> get(std::string_view name) const override
        {
            return _variables.get(name);
        }

        [[nodiscard]] std::expected<void, PlatformError> set(std::string_view name,
                                                             std::string_view value) override
        {
            return _variables.set(name, value);
        }

        [[nodiscard]] std::expected<void, PlatformError> unset(std::string_view name) override
        {
            return _variables.unset(name);
        }

        [[nodiscard]] std::expected<void, PlatformError> exportVariable(std::string_view /*name*/) override
        {
            return std::unexpected(PlatformError::IoError);
        }

        [[nodiscard]] std::vector<std::string> keys() const override { return _variables.keys(); }

      private:
        core::platform::testing::TestProcessEnvironment _variables;
    };

    auto variables = Unexportable {};
    auto const files = core::platform::testing::InMemoryFileSystem {};
    auto environment = natives::Environment { variables, files, {} };
    REQUIRE(variables.set("OLD", "old"));
    CHECK_FALSE(environment.set("OLD", "value"));
    CHECK(environment.get("OLD") == "old");
    CHECK_FALSE(environment.set("NEW", "value"));
    CHECK(environment.get("NEW") == std::nullopt);
}

TEST_CASE("natives.Environment.which")
{
    auto fixture = Fixture {};
    REQUIRE(fixture.variables.set("PATH", "/missing::/first:/second"));
    fixture.addFile("/first/tool", Ordinary);
    fixture.addFile("/second/tool", Executable);
    fixture.addFile("/elsewhere/other", Executable);

    CHECK(fixture.environment.which("tool") == programIn("/second", "tool"));
    CHECK(fixture.environment.which("other") == std::nullopt);
    CHECK(fixture.environment.which("/elsewhere/other") == "/elsewhere/other");
    CHECK(fixture.environment.which("/first/tool") == std::nullopt);
    CHECK(fixture.environment.which("tool\0"sv) == std::nullopt);
}

TEST_CASE("natives.Environment.which.programEndings")
{
    static constexpr auto Endings = std::array { ".exe"sv };
    auto fixture = Fixture {};
    auto const environment =
        natives::Environment { fixture.variables, fixture.files, { .programEndings = Endings } };
    REQUIRE(fixture.variables.set("PATH", "/bin"));
    fixture.addFile("/bin/tool", Executable);
    fixture.addFile("/bin/tool.exe", Executable);
    fixture.addFile("/bin/script.cmd", Executable);

    CHECK(environment.which("tool") == programIn("/bin", "tool.exe"));
    // Another ending belongs to the name.
    fixture.addFile("/bin/tool3.11", Executable);
    fixture.addFile("/bin/tool3.11.exe", Executable);
    CHECK(environment.which("tool3.11") == programIn("/bin", "tool3.11"));
    CHECK(environment.which("tool.exe") == programIn("/bin", "tool.exe"));
    // A path can also mean a file without an ending, but a name cannot.
    fixture.addFile("/bin/bare", Executable);
    CHECK(environment.which("/bin/bare") == "/bin/bare");
    CHECK(environment.which("/bin/tool") == "/bin/tool.exe");
    CHECK(environment.which("bare") == std::nullopt);
    REQUIRE(fixture.variables.set("PATHEXT", ".bat;;.cmd"));
    CHECK(environment.which("script") == programIn("/bin", "script.cmd"));
}

TEST_CASE("natives.Environment.temporaryDirectory")
{
    auto fixture = Fixture {};
    CHECK(fixture.environment.temporaryDirectory() == "/tmp");
    REQUIRE(fixture.variables.set("TEMPDIR", "/d"));
    REQUIRE(fixture.variables.set("TEMP", "/c"));
    REQUIRE(fixture.variables.set("TMPDIR", ""));
    CHECK(fixture.environment.temporaryDirectory() == "/c");

    auto const named = natives::Environment { fixture.variables, fixture.files, { .temporaryDirectory = [] {
                                                  return std::string { "T:\\" };
                                              } } };
    CHECK(named.temporaryDirectory() == "T:\\");
}
