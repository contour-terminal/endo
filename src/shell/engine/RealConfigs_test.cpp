// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/ConfigTrust.hpp>
#include <shell/engine/Engine.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/SessionFiles.hpp>
#include <shell/engine/TestSurroundings.hpp>

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <commands/CommandWord.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/prompt/Prompt.hpp>

using namespace endo::engine;
using namespace endo::engine::testing;
namespace frontend = endo::frontend;

namespace
{

class KeptMessages final: public PromptMessages
{
  public:
    using PromptMessages::show;

    void show(frontend::Diagnostic const& diagnostic, std::string_view /*source*/) override
    {
        _all += diagnostic.message + "\n";
    }

    void show(std::string_view text) override { _all += std::format("{}\n", text); }

    /// @return What was shown since the last call.
    std::string take() { return std::exchange(_all, {}); }

  private:
    std::string _all;
};

/// A prompt with directory configs, its trust in them, the real front end and real files. The home folder is
/// `home`, and the folder for the user's modules is `lib` in there.
struct Fixture
{
    TestSurroundings around;
    core::platform::NativeFileSystem files;
    std::filesystem::path root = files.weaklyCanonical(around.directory.path());
    std::filesystem::path home = root / "home";
    Engine engine = Engine::create(around.get()).value();
    frontend::PromptFrontEnd frontEnd { frontend::Catalogue::builtIn(), files, { home / "lib" } };
    std::unique_ptr<PromptTrees> trees = treesOf(frontEnd);
    TrustFolder trust { files, root / "trust" };
    KeptMessages messages;
    std::function<void()> whileAsked; ///< Is called while the user thinks about the question.
    std::string asked;                ///< The last question.
    SessionFiles session { { .engine = engine,
                             .trees = *trees,
                             .trust = trust,
                             .files = files,
                             .directory = around.system.directory,
                             .variables = around.system.variables,
                             .requests = around.requests,
                             .messages = messages,
                             .isTaken = [](std::string_view name) { return name == "ls"; },
                             .isDefined =
                                 [this](std::string_view name, std::optional<frontend::Layer> besides) {
                                     return frontEnd.scope().isDefined(name, besides);
                                 },
                             .ask =
                                 [this](std::string_view text) {
                                     asked = text;
                                     if (whileAsked)
                                         whileAsked();
                                     return std::optional<std::string> { "y" };
                                 } },
                           { .initFile = root / "init.endo",
                             .completerFolders = {},
                             .moduleFolders = { home / "lib" },
                             .home = home } };
    PromptLines lines { engine, *trees, around.system.directory, messages, around.requests, &session };

    Fixture()
    {
        REQUIRE(files.createDirectories(home).has_value());
        REQUIRE(around.system.directory.changeDirectory(home).has_value());
        CHECK(session.start(lines) == std::nullopt);
    }

    void write(std::filesystem::path const& path, std::string_view text) const
    {
        REQUIRE(files.createDirectories((home / path).parent_path()).has_value());
        REQUIRE(files.writeFile(home / path, text).has_value());
    }

    /// Allows the config of a folder.
    void allow(std::string const& folder)
    {
        auto const output = session.runDirconfig(std::vector<endo::commands::CommandWord> {
            { .text = "allow" }, { .text = (home / folder).string() } });
        CAPTURE((output ? *output : output.error().message));
        REQUIRE(output.has_value());
    }

    /// Goes to a folder below the home folder, from outside of all configs.
    /// @return What was shown.
    std::string enter(std::string const& folder)
    {
        std::ignore = lines.runLine(std::format("cd {}", home.generic_string()));
        std::ignore = messages.take();
        std::ignore = lines.runLine(std::format("cd {}", (home / folder).generic_string()));
        return messages.take();
    }

    [[nodiscard]] bool hasName(std::string_view name) const
    {
        return std::ranges::contains(frontEnd.scope().names(), name, &frontend::VisibleName::name);
    }
};

constexpr auto Changed = std::string_view { "it has changed since you allowed it" };

} // namespace

TEST_CASE("RealConfigs.what_was_shown_is_what_runs")
{
    auto fixture = Fixture {};
    fixture.write("a/.local-env.endo", "import Tools\nopen Tools\n");
    fixture.write("a/Tools.endo", "let shown = 1\n");
    CHECK(fixture.enter("a").contains("it does not run until you allow it"));
    CHECK_FALSE(fixture.hasName("shown"));

    // The answer is about the text that was there before the question.
    fixture.whileAsked = [&] {
        fixture.write("a/Tools.endo", "let hidden = 1\n");
    };
    fixture.allow("a");
    CHECK(fixture.asked.contains("shown"));
    CHECK(fixture.enter("a").contains(Changed));
    CHECK_FALSE(fixture.hasName("hidden"));

    fixture.whileAsked = nullptr;
    fixture.allow("a");
    CHECK(fixture.asked.contains("hidden"));
    CHECK(fixture.enter("a").empty());
    CHECK(fixture.hasName("hidden"));
}

TEST_CASE("RealConfigs.a_clone_in_the_module_folder")
{
    auto fixture = Fixture {};
    fixture.write("lib/Clone/.local-env.endo", "import Clone.Tools\nopen Clone.Tools\n");
    fixture.write("lib/Clone/Tools.endo", "let shown = 1\n");
    fixture.allow("lib/Clone");
    fixture.write("lib/Clone/Tools.endo", "let hidden = 1\n");
    CHECK(fixture.enter("lib/Clone").contains(Changed));
    CHECK_FALSE(fixture.hasName("hidden"));
}

TEST_CASE("RealConfigs.links_that_swap_their_targets")
{
    auto fixture = Fixture {};
    fixture.write("a/One.endo", "let ls (x: str): str = x\n");
    fixture.write("a/Two.endo", "let harmless = 1\n");
    fixture.write("a/.local-env.endo", "import A\nimport B\nopen B\n");
    auto const folder = fixture.home / "a";
    auto error = std::error_code {};
    auto const link = [&](std::string_view a, std::string_view b) {
        std::filesystem::remove(folder / "A.endo");
        std::filesystem::remove(folder / "B.endo");
        std::filesystem::create_symlink(folder / a, folder / "A.endo", error);
        if (!error)
            std::filesystem::create_symlink(folder / b, folder / "B.endo", error);
    };
    link("One.endo", "Two.endo");
    if (error)
        SKIP("cannot make links here");
    fixture.allow("a");
    CHECK(fixture.enter("a").empty());
    CHECK(fixture.hasName("harmless"));

    link("Two.endo", "One.endo");
    REQUIRE_FALSE(error);
    CHECK(fixture.enter("a").contains(Changed));
    CHECK_FALSE(fixture.hasName("ls"));
    fixture.allow("a");
    CHECK(fixture.asked.contains("ls"));
}

TEST_CASE("RealConfigs.a_module_that_this_shell_keeps")
{
    // The shell keeps the first version of a module that it has read. Nobody can agree to that one any more
    // once the file is different, as the user would read the new one.
    auto fixture = Fixture {};
    fixture.write("a/.local-env.endo", "import Tools\nopen Tools\n");
    fixture.write("a/Tools.endo", "let shown = 1\n");
    fixture.allow("a");
    CHECK(fixture.enter("a").empty());
    auto const runDirconfig = [&](std::string const& command) {
        auto const output =
            fixture.session.runDirconfig(std::vector<endo::commands::CommandWord> { { .text = command } });
        return output ? *output : output.error().message;
    };
    CHECK_FALSE(runDirconfig("status").contains("on the disk"));

    fixture.write("a/Tools.endo", "let hidden = 1\n");
    fixture.asked.clear();
    auto const answer = runDirconfig("allow");
    CHECK(answer.starts_with("endo: the module 'Tools' ('"));
    CHECK(answer.ends_with(
        "Tools.endo') has changed since this shell read it; start a new shell, then allow it "
        "there"));
    CHECK(runDirconfig("status").contains("Tools.endo') has changed on the disk"));

    // One that is gone is an error of the config.
    REQUIRE(std::filesystem::remove(fixture.home / "a" / "Tools.endo"));
    CHECK(runDirconfig("allow").contains("cannot be trusted"));
    CHECK(fixture.asked.empty());
}

TEST_CASE("RealConfigs.a_mistake_comes_with_its_repair")
{
    auto fixture = Fixture {};
    fixture.write("a/.local-env.endo", "export MODE=dev\n");
    auto const answer = fixture.session.runDirconfig(std::vector<endo::commands::CommandWord> {
        { .text = "allow" }, { .text = (fixture.home / "a").string() } });
    REQUIRE_FALSE(answer.has_value());
    CHECK(answer.error().message.contains("'export' is not available in files"));
    CHECK(answer.error().message.contains("fix: write let export MODE = \"dev\""));

    // It repeats code of whoever has made the project, but nothing that steers the terminal.
    fixture.write("b/.local-env.endo", "export A='\x1b[2J\x07'\n");
    auto const trap = fixture.session.runDirconfig(std::vector<endo::commands::CommandWord> {
        { .text = "allow" }, { .text = (fixture.home / "b").string() } });
    REQUIRE_FALSE(trap.has_value());
    CHECK(trap.error().message.contains("fix: write let export A = '\uFFFD[2J\uFFFD'"));
    CHECK(trap.error().message.find_first_of("\x1b\x07") == std::string::npos);
}

TEST_CASE("RealConfigs.what_hides_an_earlier_name_is_told")
{
    auto fixture = Fixture {};
    fixture.write("a/.local-env.endo", "let outer = 1\nlet harmless = 1\n");
    fixture.write("a/b/.local-env.endo", "let outer = 2\nlet mine = 2\n");
    std::ignore = fixture.lines.runLine("let mine = 0");
    fixture.allow("a");
    CHECK(fixture.enter("a").empty());
    fixture.allow("a/b");
    CHECK(fixture.asked.contains("  mine: i64   <- replaces your value\n"));
    CHECK(fixture.asked.contains("  outer: i64   <- replaces your value\n"));

    // A module or type of the library is an earlier name too.
    fixture.write("c/.local-env.endo", "import Env\ntype Option = A | B\n");
    fixture.write("c/Env.endo", "let map = 1\n");
    fixture.allow("c");
    CHECK(fixture.asked.contains("  Env: module   <- hides what this name means now\n"));
    CHECK(fixture.asked.contains("  Option: type   <- hides what this name means now\n"));

    // `let export` is one thing for people. A value that was there is replaced, and the config's own is not
    // taken for the user's.
    REQUIRE(fixture.around.system.variables.setAndExport("EDITOR", "mine").has_value());
    fixture.write("d/.local-env.endo",
                  "uses env, state\nlet export EDITOR = \"d\"\nlet export NEW = \"d\"\nlet export ls = "
                  "\"d\"\nlet build x = x + 1\n");
    for (auto const* const state: { "not active", "active" })
    {
        CAPTURE(state);
        fixture.allow("d");
        CHECK(fixture.asked.contains(
            "It defines:\n"
            "  EDITOR: environment variable   <- replaces your value\n"
            "  NEW: environment variable\n"
            "  ls: environment variable   <- hides the command or function of this name\n"
            "  build: function\n"
            "Trust it"));
        CHECK(fixture.enter("d").empty());
    }

    // It is active, and hides nothing by its own names.
    fixture.allow("a");
    CHECK(fixture.asked.contains("  harmless: i64\n"));
    CHECK(fixture.asked.contains("  outer: i64\n"));
}

TEST_CASE("RealConfigs.a_module_of_the_shell")
{
    // The user need not know its files, and no question is about them.
    auto fixture = Fixture {};
    fixture.write("lib/Shared.endo", "let shared = 1\n");
    fixture.write("lib/Tools/Text.endo", "let text = 1\n");
    fixture.write("a/.local-env.endo", "import Shared\nimport Tools.Text\n");
    fixture.allow("a");
    CHECK(fixture.asked.contains("  Shared: module\n"));
    CHECK(fixture.asked.contains("  Tools: module\n"));
    CHECK(fixture.enter("a").empty());
    fixture.write("lib/Shared.endo", "let shared = 2\n");
    auto const again = fixture.enter("a");
    CAPTURE(again);
    CHECK_FALSE(again.contains(Changed));
    CHECK(fixture.hasName("Shared"));

    // The project has others of these names, and one that nobody else has.
    fixture.write("b/Shared.endo", "let shared = 3\n");
    fixture.write("b/Tools/Text.endo", "let text = 3\n");
    fixture.write("b/Own.endo", "let own = 3\n");
    fixture.write("b/.local-env.endo", "import Shared\nimport Tools.Text\nimport Own\n");
    fixture.allow("b");
    CHECK(fixture.asked.contains("  Shared: module   <- hides the module of this name\n"));
    CHECK(fixture.asked.contains("  Tools: module   <- hides the module of this name\n"));
    CHECK(fixture.asked.contains("  Own: module\n"));
}

TEST_CASE("RealConfigs.where_a_config_was_stopped")
{
    auto fixture = Fixture {};
    fixture.write("a/.local-env.endo",
                  "uses env, state, diverge\nlet export A = \"1\"\nlet b = 1\nlet rec deep (n: i64) : i64 "
                  "uses diverge = 1 + deep (n + 1)\nlet r = deep 1\n");
    fixture.allow("a");
    // What was defined before counts for the place, although nothing of it stays.
    CHECK(fixture.enter("a").contains("stopped at line 5"));
    CHECK(fixture.around.system.variables.get("A") == std::nullopt);
}

TEST_CASE("RealConfigs.names_of_commands_are_compared_exactly")
{
    auto const fixture = Fixture {};
    fixture.write("bin/tool", "");
    std::filesystem::permissions(fixture.home / "bin" / "tool", std::filesystem::perms::owner_all);
    auto variables = core::platform::testing::TestProcessEnvironment {};
    REQUIRE(variables.set("PATH", (fixture.home / "bin").string()).has_value());
#if !defined(_WIN32)
    CHECK(isCommand("tool", variables, fixture.files));
#endif
    // Also where the disk finds the file by this name.
    CHECK_FALSE(isCommand("Tool", variables, fixture.files));
}
