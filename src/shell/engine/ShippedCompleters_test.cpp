// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/ConfigTrust.hpp>
#include <shell/engine/Engine.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/SessionFiles.hpp>
#include <shell/engine/TestSurroundings.hpp>

#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>

/// The completers that Endo ships, loaded as the prompt does it.

using namespace endo::engine;
using namespace endo::engine::testing;
namespace frontend = endo::frontend;

namespace
{

/// Keeps what is shown, with its place.
class KeptMessages final: public PromptMessages
{
  public:
    void show(frontend::Diagnostic const& diagnostic, std::string_view source) override
    {
        all += frontend::formatDiagnostic(diagnostic, source);
    }

    void show(std::string_view text) override { all += std::string { text } + '\n'; }

    [[nodiscard]] std::string take() { return std::exchange(all, {}); }

    std::string all;
};

/// What to ask a completer, and what has to be among its answers. None of these runs a program.
struct Question
{
    std::string_view command;
    std::vector<std::string> arguments;
    std::string prefix;
    std::string_view answer;
};

} // namespace

TEST_CASE("ShippedCompleters")
{
    auto const questions = std::vector<Question> {
        { .command = "claude", .arguments = { "mcp" }, .prefix = "", .answer = "serve" },
        { .command = "cmake", .arguments = { "--config" }, .prefix = "", .answer = "Debug" },
        { .command = "ctest", .arguments = { "-C" }, .prefix = "", .answer = "Release" },
        { .command = "flatpak", .arguments = {}, .prefix = "", .answer = "install" },
        { .command = "gh", .arguments = { "pr" }, .prefix = "", .answer = "checkout" },
        { .command = "glab", .arguments = { "project" }, .prefix = "", .answer = "clone" },
        { .command = "scp", .arguments = {}, .prefix = "-", .answer = "-r" },
        { .command = "ssh", .arguments = {}, .prefix = "", .answer = "server1" },
        { .command = "ssh-copy-id", .arguments = { "-n" }, .prefix = "", .answer = "server1" },
    };
    auto const folder = std::filesystem::path { ENDO_SHIPPED_COMPLETERS };

    // Each of them is asked. Names that begin with an upper-case letter are modules.
    auto shipped = std::set<std::string> {};
    for (auto const& entry: std::filesystem::directory_iterator { folder })
        if (auto const name = entry.path().stem().string(); name.front() >= 'a')
            shipped.insert(name);
    auto const asked =
        questions | std::views::transform([](Question const& each) { return std::string { each.command }; })
        | std::ranges::to<std::set>();
    CHECK(shipped == asked);

    auto around = TestSurroundings {};
    auto files = core::platform::NativeFileSystem {};
    auto const home = around.directory / "home";
    // The library has files of its own.
    around.system.files.addFile(home.generic_string() + "/.ssh/config",
                                "Host server1\n  User me\nHost *.example.com\n");
    REQUIRE(around.system.variables.set("HOME", home.generic_string()));

    auto engine = Engine::create(around.get()).value();
    auto frontEnd = frontend::PromptFrontEnd { frontend::Catalogue::builtIn(), files, {} };
    auto const trees = treesOf(frontEnd);
    auto trust = TrustFolder { files, around.directory / "trust" };
    auto messages = KeptMessages {};
    auto session = SessionFiles { { .engine = engine,
                                    .trees = *trees,
                                    .trust = trust,
                                    .files = files,
                                    .directory = around.system.directory,
                                    .variables = around.system.variables,
                                    .requests = around.requests,
                                    .messages = messages,
                                    .isTaken = [](std::string_view) { return false; },
                                    .ask = [](std::string_view) { return std::optional<std::string> {}; } },
                                  { .initFile = around.directory / "init.endo",
                                    .completerFolders = {},
                                    .shippedCompleterFolders = { folder },
                                    .home = home } };
    auto lines = PromptLines { engine, *trees, around.system.directory, messages, around.requests, &session };

    for (auto const& [command, arguments, prefix, answer]: questions)
    {
        CAPTURE(command);
        // Each is for the command of its name.
        session.needCompleters(lines, command);
        CHECK(messages.take().empty());
        CHECK(around.output.take().empty());
        CHECK(around.errors.take().empty());
        auto const found = engine.complete(command, arguments, prefix, std::chrono::seconds { 30 });
        CHECK(found.has_value());
        CHECK(std::ranges::contains(found.value_or(std::vector<Completion> {}), answer, &Completion::text));
    }
}
