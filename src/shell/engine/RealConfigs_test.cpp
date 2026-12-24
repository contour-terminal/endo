// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/ConfigTrust.hpp>
#include <shell/engine/Engine.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/SessionFiles.hpp>
#include <shell/engine/TestSurroundings.hpp>

#include <core/platform/NativeFileSystem.hpp>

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
        all += diagnostic.message + "\n";
    }

    void show(std::string_view text) override { all += std::format("{}\n", text); }

    /// @return What was shown since the last call.
    std::string take() { return std::exchange(all, {}); }

  private:
    std::string all;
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
        auto const output = session.runDirconfig({ { "allow", (home / folder).string() } });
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

constexpr auto Changed = std::string_view { "directory config has changed since you trusted it" };

} // namespace

TEST_CASE("RealConfigs.what_was_shown_is_what_runs")
{
    auto fixture = Fixture {};
    fixture.write("a/.local-env.endo", "import Tools\nopen Tools\n");
    fixture.write("a/Tools.endo", "let shown = 1\n");
    CHECK(fixture.enter("a").contains("found but not trusted"));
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
        auto const output = fixture.session.runDirconfig({ { command } });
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

TEST_CASE("RealConfigs.what_hides_an_earlier_name_is_told")
{
    auto fixture = Fixture {};
    fixture.write("a/.local-env.endo", "let outer = 1\nlet harmless = 1\n");
    fixture.write("a/b/.local-env.endo", "let outer = 2\nlet mine = 2\n");
    std::ignore = fixture.lines.runLine("let mine = 0");
    fixture.allow("a");
    CHECK(fixture.enter("a").empty());
    fixture.allow("a/b");
    CHECK(fixture.asked.contains("  mine: i64   <- hides what this name means now\n"));
    CHECK(fixture.asked.contains("  outer: i64   <- hides what this name means now\n"));

    // A module or type of the library is an earlier name too.
    fixture.write("c/.local-env.endo", "import Env\ntype Option = A | B\n");
    fixture.write("c/Env.endo", "let map = 1\n");
    fixture.allow("c");
    CHECK(fixture.asked.contains("  Env: module   <- hides what this name means now\n"));
    CHECK(fixture.asked.contains("  Option: type   <- hides what this name means now\n"));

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
