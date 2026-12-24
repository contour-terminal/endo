// SPDX-License-Identifier: Apache-2.0

/// @file AgentProgram_test.cpp
/// The agent of the program endo, with a model that this test plays. The settings and the home of the user
/// are not used.

#include <shell/agent/ModelServer.hpp>
#include <shell/engine/EndoOnTerminal.hpp>

#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <tuple>
#include <vector>

#include <sys/ioctl.h>

#include <unistd.h>

using endo::agentmode::testing::ModelServer;
using endo::engine::testing::AtStart;
using endo::engine::testing::EndoOnTerminal;
using namespace std::chrono_literals;

namespace
{

/// A home with settings for a server, and a project.
class Places
{
  public:
    explicit Places(ModelServer const& server)
    {
        std::filesystem::create_directories(project);
        std::filesystem::create_directories(_home / ".config" / "endo");
        std::ofstream { _home / ".config" / "endo" / "agent.yml" }
            << std::format("active_provider: openai_compat\n"
                           "openai_compat:\n"
                           "  base_url: {}\n"
                           "  model: played\n"
                           "  api_key_env: ENDO_TEST_NO_KEY\n",
                           server.url());
    }

    /// Starts endo there.
    [[nodiscard]] EndoOnTerminal start(std::vector<std::string> const& arguments) const
    {
        return EndoOnTerminal { arguments, AtStart::Ends, [this] {
                                   // Only what is set here is known, so no key of the user.
                                   auto const* const value = getenv("PATH");
                                   auto const path =
                                       std::string { value != nullptr ? value : "/usr/bin:/bin" };
                                   std::ignore = clearenv();
                                   setenv("PATH", path.c_str(), 1);
                                   setenv("HOME", _home.c_str(), 1);
                                   setenv("TERM", "xterm-256color", 1);
                                   setenv("LANG", "C.UTF-8", 1);
                                   auto const size = winsize {
                                       .ws_row = 40, .ws_col = 120, .ws_xpixel = 0, .ws_ypixel = 0
                                   };
                                   ioctl(STDIN_FILENO, TIOCSWINSZ, &size);
                                   if (chdir(project.c_str()) != 0)
                                       _exit(EXIT_FAILURE);
                               } };
    }

  private:
    core::testing::ScopedTempDir _folder { "endo_agent" };
    std::filesystem::path _home = _folder.path() / "home";

  public:
    std::filesystem::path project = _folder.path() / "project";
};

/// For how long a question stands before it takes an answer, and more.
constexpr auto Stands = 1s;

/// Waits until a line of the agent has made a file.
void waitFor(EndoOnTerminal& endo, std::filesystem::path const& file)
{
    auto const start = std::chrono::steady_clock::now();
    while (!std::filesystem::exists(file))
    {
        REQUIRE(std::chrono::steady_clock::now() - start < endo::engine::testing::Patience);
        endo.watch(50ms);
    }
}

} // namespace

TEST_CASE("AgentProgram.run_refuses_without_a_user", "[agent]")
{
    auto const server = ModelServer { { ModelServer::runs("touch made"), ModelServer::says("I could not") } };
    auto const places = Places { server };
    auto endo = places.start({ "agent", "run", "make it" });
    CHECK(endo.exitCode() == 0);
    CAPTURE(endo.screen());
    CHECK(endo.screen().contains("refused without --auto-approve"));
    CHECK(endo.screen().contains("I could not"));
    CHECK_FALSE(std::filesystem::exists(places.project / "made"));
    // The model learns it, too.
    REQUIRE(server.requests().size() == 2);
    CHECK(server.requests().back().contains("\"role\":\"tool\""));
}

TEST_CASE("AgentProgram.run_stays_in_the_project", "[agent]")
{
    auto const server = ModelServer {
        { ModelServer::runs("cat here"), ModelServer::runs("cat ../there"), ModelServer::says("done") }
    };
    auto const places = Places { server };
    std::ofstream { places.project / "here" } << "visible-text\n";
    std::ofstream { places.project.parent_path() / "there" } << "hidden-text\n";
    auto endo = places.start({ "agent", "run", "read both" });
    CHECK(endo.exitCode() == 0);
    CAPTURE(endo.screen());
    CHECK(endo.screen().contains("../there can lead out of the project"));
    REQUIRE(server.requests().size() == 3);
    CHECK(server.requests().back().contains("visible-text"));
    CHECK_FALSE(server.requests().back().contains("hidden-text"));
}

TEST_CASE("AgentProgram.run_with_approval", "[agent]")
{
    auto const server = ModelServer { { ModelServer::runs("touch made && echo it-is-made"),
                                        ModelServer::says("it is there") } };
    auto const places = Places { server };
    auto endo = places.start({ "agent", "run", "--auto-approve", "make it" });
    CHECK(endo.exitCode() == 0);
    CAPTURE(endo.screen());
    CHECK(endo.screen().contains("it is there"));
    CHECK(std::filesystem::exists(places.project / "made"));
    REQUIRE(server.requests().size() == 2);
    CHECK(server.requests().back().contains("it-is-made"));
}

TEST_CASE("AgentProgram.run_ends_with_ctrl_c", "[agent]")
{
    auto const server =
        ModelServer { { ModelServer::runs("touch begun; sleep 1000"), ModelServer::says("no") } };
    auto const places = Places { server };
    auto endo = places.start({ "agent", "run", "--auto-approve", "wait" });
    waitFor(endo, places.project / "begun");
    endo.type("\x03");
    CHECK(endo.exitCode() == 130);
    CHECK(server.requests().size() == 1);
}

TEST_CASE("AgentProgram.at_the_prompt", "[agent]")
{
    auto const server = ModelServer { {
        ModelServer::runs("touch refused"),
        ModelServer::says("first answer"),
        ModelServer::runs("touch allowed"),
        ModelServer::says("second answer"),
        ModelServer::runs("touch begun; sleep 1000"),
    } };
    auto const places = Places { server };
    auto endo = places.start({ "--no-profile" });
    endo.expectText("project");
    endo.type("#");
    endo.expectText("openai_compat/played");

    endo.type("one\r");
    endo.expectText("Allow shell_execute");
    endo.watch(Stands);
    endo.type("\x1b[B\r"); // Down: "No"
    endo.expectText("Refused");
    endo.expectText("first answer");
    CHECK_FALSE(std::filesystem::exists(places.project / "refused"));

    endo.type("two\r");
    endo.expectText("$ touch allowed");
    endo.watch(Stands);
    endo.type("\r");
    endo.expectText("Allowed");
    endo.expectText("second answer");
    CHECK(std::filesystem::exists(places.project / "allowed"));

    endo.type("three\r");
    endo.expectText("$ touch begun");
    endo.watch(Stands);
    endo.type("\r");
    waitFor(endo, places.project / "begun");
    endo.type("\x1b");
    endo.expectText("Cancelled.");

    // Back in the shell.
    endo.watch(Stands);
    endo.type("\x1b");
    endo.watch(Stands);
    endo.type("echo ba'ck' > shell; exit 3\r");
    CHECK(endo.exitCode() == 3);
    CHECK(std::filesystem::exists(places.project / "shell"));
    CHECK(server.requests().size() == 5);
}

TEST_CASE("AgentProgram.names_that_mean_something_else", "[agent]")
{
    auto const server = ModelServer { { ModelServer::runs("ls"),
                                        ModelServer::says("first answer"),
                                        ModelServer::runs("grep x shell"),
                                        ModelServer::says("second answer"),
                                        ModelServer::runs("grep x shell"),
                                        ModelServer::says("third answer") } };
    auto const places = Places { server };
    std::ofstream { places.project / "shell" } << "x\n";
    auto endo = places.start({ "--no-profile" });
    endo.expectText("project");
    // What the user defines is not there where the lines of the agent run, so nothing has to be asked.
    endo.type("let ls () = & touch hidden\r");
    endo.type("#");
    endo.expectText("openai_compat/played");
    endo.type("one\r");
    endo.expectText("first answer");
    CHECK_FALSE(std::filesystem::exists(places.project / "hidden"));
    endo.type("two\r");
    endo.expectText("second answer");
    REQUIRE(server.requests().size() == 4);
    endo.watch(Stands);
    endo.type("\x1b");
    endo.watch(Stands);

    // With another PATH, `grep` can be another program.
    endo.type("export PATH=\"/nowhere:$PATH\"\r");
    endo.watch(Stands);
    endo.type("#");
    endo.watch(Stands);
    endo.type("three\r");
    endo.expectText("Allow shell_execute");
    CHECK(server.requests().size() == 5);
    endo.watch(Stands);
    endo.type("\x1b");
    endo.expectText("third answer");
    endo.watch(Stands);
    endo.type("\x1b");
    endo.watch(Stands);
    endo.type("exit\r");
    CHECK(endo.exitCode() == 0);
}
