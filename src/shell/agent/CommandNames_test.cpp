// SPDX-License-Identifier: Apache-2.0
#include <shell/agent/CommandNames.hpp>

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/PathUtils.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <agent/CommandSafetyAnalyzer.hpp>
#include <frontend/check/TestInference.hpp>

using namespace endo;
using agent::NameMeaning;
using agent::ToolRisk;
using agentmode::CommandNames;

namespace
{

/// A computer with folders of programs.
struct Computer
{
    Computer()
    {
        for (auto const& each: { system, project / "bin" })
            std::filesystem::create_directories(each);
        install(system, "grep");
        install(system, "git");
        install(system, "sort");
        environment.set("PATH", system.string()).value();
    }

    static void install(std::filesystem::path const& where, std::string_view name)
    {
#if defined(_WIN32)
        std::ofstream { where / std::format("{}.exe", name) } << "x";
#else
        std::ofstream { where / name } << "#!/bin/sh\n";
        std::filesystem::permissions(where / name, std::filesystem::perms::owner_all);
#endif
    }

    /// Defines something in the session.
    void define(std::string_view definition)
    {
        auto const exports = frontend::testing::exportsOf({ { .name = "session:1", .source = definition } });
        auto const& defined = exports.at("session:1");
        auto const names = defined->values | std::views::keys | std::ranges::to<std::vector>();
        std::ignore = session.define(defined, names, {}, frontend::Layer::Prompt);
    }

    [[nodiscard]] CommandNames names() const
    {
        return CommandNames { { .session = session,
                                .environment = environment,
                                .files = core::platform::NativeFileSystem::instance(),
                                .folder = project,
                                .startPath = startPath } };
    }

    [[nodiscard]] ToolRisk riskOf(std::string_view line) const
    {
        auto const all = names();
        return agent::CommandSafetyAnalyzer::classify(
                   line,
                   { .meaningOf = std::bind_front(&CommandNames::meaningOf, &all),
                     .project = agent::ProjectFolder { project, folder.path() } })
            .risk;
    }

    core::testing::ScopedTempDir folder { "endo_command_names" };
    std::filesystem::path system = folder.path() / "system";
    std::filesystem::path project = folder.path() / "project";
    std::optional<std::string> startPath = system.string();
    core::platform::testing::TestProcessEnvironment environment;
    frontend::PromptScope session = agentmode::newSession();
};

/// Lines that only read, each with `ls` in another place.
constexpr auto LinesWithLs =
    std::to_array<std::string_view>({ "ls", "ls -l", "grep x y | ls", "ls | sort", "pwd; ls", "pwd && ls" });

} // namespace

TEST_CASE("CommandNames.new_session", "[agent]")
{
    auto const computer = Computer {};
    // One is built in, one a program.
    CHECK(computer.names().meaningOf("ls") == NameMeaning::Command);
    CHECK(computer.names().meaningOf("grep") == NameMeaning::Command);
    CHECK(computer.names().meaningOf("no-such-program") == NameMeaning::Unknown);
    CHECK(computer.names().meaningOf("") == NameMeaning::Unknown);
    for (auto const line: LinesWithLs)
    {
        INFO("line: " << line);
        CHECK(computer.riskOf(line) == ToolRisk::ReadOnly);
    }
}

TEST_CASE("CommandNames.definition_in_the_session", "[agent]")
{
    for (auto const* const definition: { "let ls = 1", "let ls () = 1", "let ls x = x" })
    {
        INFO("definition: " << definition);
        auto computer = Computer {};
        computer.define(definition);
        for (auto const line: LinesWithLs)
        {
            INFO("line: " << line);
            CHECK(computer.riskOf(line) == ToolRisk::Unknown);
        }
        CHECK(computer.riskOf("pwd") == ToolRisk::ReadOnly);
    }
    auto computer = Computer {};
    computer.define("let git () = 1\nlet touch () = 1");
    CHECK(computer.names().meaningOf("git") == NameMeaning::Unknown);
    // Nor can it be allowed for good.
    CHECK(computer.riskOf("touch x") == ToolRisk::Unknown);
}

TEST_CASE("CommandNames.definition_in_the_line", "[agent]")
{
    auto const computer = Computer {};
    for (auto const* const line:
         { "let ls = & touch x; ls", "let ls = 1; ls", "let ls () = 1\nls", "pwd; let ls = 1; ls" })
    {
        INFO("line: " << line);
        CHECK(computer.riskOf(line) >= ToolRisk::Unknown);
    }
}

TEST_CASE("CommandNames.other_path", "[agent]")
{
    auto computer = Computer {};
    // A config has put something in front, or taken PATH away.
    auto const other = computer.folder.path() / "other";
    std::filesystem::create_directories(other);
    Computer::install(other, "grep");
    computer.environment.set("PATH", other.string()).value();
    CHECK(computer.riskOf("grep x y") == ToolRisk::Unknown);
    CHECK(computer.riskOf("pwd") == ToolRisk::ReadOnly); // Always built in, so PATH does not matter.
    // This is built in, too, but the program takes over for some options.
    CHECK(computer.riskOf("ls") == ToolRisk::Unknown);
    computer.environment.unset("PATH").value();
    CHECK(computer.riskOf("grep x y") == ToolRisk::Unknown);
    CHECK(computer.riskOf("ls | grep x") == ToolRisk::Unknown);
}

TEST_CASE("CommandNames.program_of_the_project", "[agent]")
{
    // The agent could have written it.
    auto computer = Computer {};
    Computer::install(computer.project / "bin", "grep");
    computer.startPath = (computer.project / "bin").string();
    computer.environment.set("PATH", *computer.startPath).value();
    CHECK(computer.riskOf("grep x y") == ToolRisk::Unknown);
    Computer::install(computer.project / "bin", "ls");
    CHECK(computer.riskOf("ls -l") == ToolRisk::Unknown);
    // A folder that depends on where the line runs is no better.
    computer.startPath = "bin";
    computer.environment.set("PATH", "bin").value();
    CHECK(computer.riskOf("grep x y") == ToolRisk::Unknown);
}
