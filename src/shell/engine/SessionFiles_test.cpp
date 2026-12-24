// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/ConfigTrust.hpp>
#include <shell/engine/Engine.hpp>
#include <shell/engine/PromptLines.hpp>
#include <shell/engine/SessionFiles.hpp>
#include <shell/engine/SlowNotice.hpp>
#include <shell/engine/TestSurroundings.hpp>

#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/PathUtils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if !defined(_WIN32)
    #include <sys/stat.h>
#endif

#include <commands/CommandError.hpp>
#include <commands/CommandWord.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <typedtree/Tree.hpp>

using namespace endo::engine;
using namespace endo::engine::testing;
namespace frontend = endo::frontend;
using endo::commands::CommandWord;
using endo::commands::WordOrigin;
using frontend::InputStatus;
using frontend::Layer;
using frontend::PartEnd;
using frontend::SessionFile;

namespace
{

using Texts = std::vector<std::string>;

/// Divides a text, without empty parts.
Texts divided(std::string_view text, std::string_view separator)
{
    auto parts = Texts {};
    for (auto const part: text | std::views::split(separator))
        if (!part.empty())
            parts.emplace_back(std::string_view { part });
    return parts;
}

/// Stands for the front end. A text has one of these on each line:
///   print X, set NAME VALUE, cd FOLDER, exit CODE (of a program), source FILE and leave (the
///   shell), loop (without end), import FILE (in the folder of the file), define NAME, wrong (is left out),
///   faulty (nothing runs)
/// Typed lines can be joined with ` && `.
class TextTrees final: public PromptTrees
{
  public:
    Texts log;                            ///< Layers that were opened and closed, and files that were read.
    std::function<void()> afterReadFile;  ///< Is called by readFile(), as if the file did it.
    std::function<void()> afterResolving; ///< Is called whenever a config was resolved.

    [[nodiscard]] std::unique_ptr<InputTrees> readLine(std::string source,
                                                       std::filesystem::path const& /*folder*/) override
    {
        return std::make_unique<Input>(*this, divided(source, " && "), Layer::Prompt, InputStatus::Ready);
    }

    [[nodiscard]] std::unique_ptr<InputTrees> readFile(std::string source,
                                                       std::filesystem::path const& path,
                                                       SessionFile kind,
                                                       Layer layer) override
    {
        log.push_back(std::format("read {} {}", std::to_underlying(kind), path.filename().string()));
        if (afterReadFile)
            afterReadFile();
        return inputOf(withModules(path, std::move(source)), kind, layer);
    }

    [[nodiscard]] std::vector<frontend::ReleasedDefinition> finished(
        std::string_view /*session*/,
        std::optional<std::vector<endo::typedtree::BindingId>> const& /*counted*/,
        PartEnd /*end*/) override
    {
        return {};
    }

    [[nodiscard]] std::optional<frontend::PromptSource> sourceOf(std::string_view /*session*/) const override
    {
        return std::nullopt;
    }

    [[nodiscard]] Layer openLayer() override
    {
        ++_layers;
        log.push_back(std::format("open {}", _layers));
        return Layer { _layers };
    }

    [[nodiscard]] std::vector<frontend::ReleasedDefinition> closeLayer(Layer layer) override
    {
        log.push_back(std::format("close {}", std::to_underlying(layer)));
        return {};
    }

    [[nodiscard]] std::expected<std::unique_ptr<ResolvedConfig>, std::string> resolveConfig(
        std::filesystem::path const& path) override
    {
        auto config =
            _files.readFile(path).transform([&](std::string text) -> std::unique_ptr<ResolvedConfig> {
                auto files = withModules(path, std::move(text));
                files.front().path = _files.weaklyCanonical(path);
                return std::make_unique<Config>(*this, std::move(files));
            });
        if (afterResolving)
            afterResolving();
        return config;
    }

  private:
    class Input final: public InputTrees
    {
      public:
        Input(TextTrees& all, Texts parts, Layer layer, InputStatus status, std::string file = {}):
            _all { &all },
            _file { std::move(file) },
            _parts { std::move(parts) },
            _layer { layer },
            _status { status }
        {
            for (auto const& part: _parts)
                for (auto const& line: divided(part, "\n"))
                {
                    if (line == "wrong" || line == "faulty")
                        _diagnostics.push_back(
                            { .message = line + " statement",
                              .file = {},
                              .range = { .line = 1, .column = 1, .endLine = 1, .endColumn = 2 },
                              .hint = {} });
                }
        }

        [[nodiscard]] InputStatus status() const override { return _status; }

        [[nodiscard]] std::span<frontend::Diagnostic const> diagnostics() const override
        {
            return _diagnostics;
        }

        [[nodiscard]] std::expected<std::optional<frontend::PromptPart>, std::vector<frontend::Diagnostic>>
        next(PartEnd previous, std::filesystem::path const& /*folder*/) override
        {
            if (previous != PartEnd::Succeeded || _position == _parts.size())
                return std::nullopt;
            auto tree = _all->treeOf(_parts.at(_position++), _file);
            auto session = std::string { tree.moduleName() };
            return frontend::PromptPart { .session = std::move(session),
                                          .layer = _layer,
                                          .range = {},
                                          .tree = std::move(tree),
                                          .modules = {},
                                          .notices = {} };
        }

      private:
        TextTrees* _all;
        std::string _file; ///< Empty for a typed line.
        Texts _parts;
        Layer _layer;
        InputStatus _status;
        std::vector<frontend::Diagnostic> _diagnostics;
        std::size_t _position = 0;
    };

    class Config final: public ResolvedConfig
    {
      public:
        Config(TextTrees& all, std::vector<frontend::NeededFile> files):
            _all { &all }, _texts { std::move(files) }
        {
        }

        [[nodiscard]] std::span<frontend::NeededFile const> files() const override { return _texts; }

        [[nodiscard]] std::expected<std::vector<frontend::DefinedName>, std::string> definedNames()
            const override
        {
            auto const& text = _texts.front().text;
            if (text.contains("wrong") || text.contains("faulty"))
                return std::unexpected { std::string { "line 1: a mistake\nline 2: a\x1b mistake" } };
            auto names = std::vector<frontend::DefinedName> {};
            for (auto const& line: divided(text, "\n"))
            {
                if (line.starts_with("define "))
                    names.push_back({ .name = line.substr(7),
                                      .kind = frontend::DefinedKind::Function,
                                      .type = "unit -> i64" });
                if (line.starts_with("set "))
                    names.push_back({ .name = divided(line, " ").at(1),
                                      .kind = frontend::DefinedKind::EnvironmentVariable,
                                      .type = {} });
            }
            return names;
        }

        [[nodiscard]] std::unique_ptr<InputTrees> read(Layer layer) const override
        {
            _all->log.push_back(std::format("read {} {}",
                                            std::to_underlying(SessionFile::DirectoryConfig),
                                            _texts.front().path.filename().string()));
            if (_all->afterReadFile)
                _all->afterReadFile();
            return _all->inputOf(_texts, SessionFile::DirectoryConfig, layer);
        }

      private:
        TextTrees* _all;
        std::vector<frontend::NeededFile> _texts;
    };

    [[nodiscard]] std::unique_ptr<InputTrees> inputOf(std::span<frontend::NeededFile const> needed,
                                                      SessionFile kind,
                                                      Layer layer)
    {
        auto const& source = needed.front().text;
        auto const status =
            source.contains("faulty") || (kind == SessionFile::DirectoryConfig && source.contains("wrong"))
                ? InputStatus::Faulty
                : InputStatus::Ready;
        auto text = std::string {};
        for (auto const& file: needed)
            text += file.text + '\n';
        return std::make_unique<Input>(
            *this, Texts { std::move(text) }, layer, status, needed.front().path.filename().string());
    }

    [[nodiscard]] std::vector<frontend::NeededFile> withModules(std::filesystem::path const& path,
                                                                std::string text) const
    {
        auto files = std::vector { frontend::NeededFile { .path = path, .text = std::move(text) } };
        for (auto const& line: divided(files.front().text, "\n"))
            if (line.starts_with("import "))
            {
                auto const module = path.parent_path() / line.substr(7);
                files.push_back({ .path = module, .text = _files.readFile(module).value() });
            }
        return files;
    }

    [[nodiscard]] endo::typedtree::Tree treeOf(std::string_view text, std::string const& file)
    {
        text = text.substr(0, text.find_last_not_of('\n') + 1);
        if (text == "source evil.endo at the end")
        {
            auto door = opening(std::format("door-{}", ++_trees));
            door.commands = R"((command "source"))";
            auto const start = door.declarations.find("(callDirect");
            auto const end = door.declarations.find("(value 1");
            door.declarations.replace(start, end - start, R"((match 0 @1:1-1:9
      (command print 7 @1:1-1:9 (builtinCommand "source" @1:1-1:9 (string "evil.endo" 2 @1:1-1:9)))
      (arm (wildcard 7 @1:1-1:9) (unit 0 @1:1-1:9))))
  )");
            return sessionTree(door);
        }
        if (text.starts_with("source "))
            return runningBuiltin(std::format("source-{}", ++_trees), "source", text.substr(7));
        if (text == "leave")
            return treeFile("prompt-commands-that-fail/exit");
        auto statements = std::string {};
        auto commands = std::string {};
        auto uses = std::string {};
        auto records = std::string {};
        auto locals = 0;
        for (auto const& line: divided(text, "\n"))
        {
            auto const words = divided(line, " ");
            auto const& action = words.front();
            auto const rest = line.substr(std::min(line.size(), action.size() + 1));
            if (action == "print")
            {
                statements += printText(rest);
            }
            else if (action == "set")
            {
                uses = R"((builtin "Env.set" (type 9) (arity 2) (generics)))";
                statements += setVariable(words.at(1), words.at(2));
            }
            else if (action == "loop")
            {
                statements += EndlessLoop;
            }
            else if (action == "completes")
            {
                records =
                    R"((record "builtin" "Completion" 0 (field "text" 2) (field "description" 2) (field "detail" 2)))";
                uses = R"((builtin "Completion.register" (type 16) (arity 2) (generics)))";
                statements += std::format(
                    R"((callDirect (builtin "Completion.register") 0 @1:1-1:9 (typeArgs) (string "{}" 2 @1:1-1:9)
          (lambda 14 @1:1-1:9 (params (0 "arguments" 13) (1 "start" 2)) (captures) (notChecked)
            (list 11 @1:1-1:9))))",
                    rest);
            }
            else if (action == "exit")
            {
                statements += runProgram(line, std::exchange(locals, locals + 2));
            }
            else if (action == "cd")
            {
                commands = R"((command "cd"))";
                statements += std::format(R"((match 0 @1:1-1:9
      (command print 7 @1:1-1:9 (builtinCommand "cd" @1:1-1:9 (string "{}" 2 @1:1-1:9)))
      (arm (wildcard 7 @1:1-1:9) (unit 0 @1:1-1:9))))",
                                          rest);
            }
        }
        return sessionTree({ .name = std::format("part-{}", ++_trees),
                             .file = file,
                             .records = records,
                             .uses = uses,
                             .commands = commands,
                             .statements = statements });
    }

    core::platform::NativeFileSystem _files;
    uint32_t _layers = 0;
    int _trees = 0;
};

class KeptMessages final: public PromptMessages
{
  public:
    void show(frontend::Diagnostic const& diagnostic, std::string_view /*source*/) override
    {
        all.push_back(diagnostic.message);
    }

    void show(std::string_view text) override { all.emplace_back(text); }

    [[nodiscard]] Texts take() { return std::exchange(all, {}); }

    Texts all;
};

/// A prompt whose home folder is `home` in a folder of its own.
struct Fixture
{
    TestSurroundings around;
    core::platform::NativeFileSystem files;
    std::filesystem::path root = files.weaklyCanonical(around.directory.path());
    std::filesystem::path home = root / "home";
    Engine engine = Engine::create(around.get()).value();
    TextTrees trees;
    TrustFolder trust { files, root / "trust" };
    KeptMessages messages;
    std::optional<std::string> answer = "y"; ///< To the question about the trust.
    std::string asked;                       ///< The last question.
    SessionFiles session { { .engine = engine,
                             .trees = trees,
                             .trust = trust,
                             .files = files,
                             .directory = around.system.directory,
                             .variables = around.system.variables,
                             .requests = around.requests,
                             .messages = messages,
                             .isTaken = [](std::string_view name) { return name == "ls"; },
                             .isDefined = [](std::string_view name,
                                             auto /*besides*/) { return name == "mine"; },
                             .ask =
                                 [this](std::string_view text) {
                                     asked = text;
                                     return answer;
                                 } },
                           { .initFile = root / "init.endo",
                             .completerFolders = { root / "mine" },
                             .shippedCompleterFolders = { root / "installed" },
                             .home = home } };
    PromptLines lines { engine, trees, around.system.directory, messages, around.requests, &session };

    Fixture() { enter("home"); }

    /// Writes a file, and makes its folder.
    void write(std::filesystem::path const& path, std::string_view text) const
    {
        REQUIRE(files.createDirectories((root / path).parent_path()).has_value());
        REQUIRE(files.writeFile(root / path, text).has_value());
    }

    /// Writes the config of a folder and allows it.
    void allowed(std::filesystem::path const& folder, std::string_view text)
    {
        write(folder / DirectoryConfigName, text);
        REQUIRE(dirconfig({ "allow", (root / folder).string() }).starts_with("endo: trusted "));
    }

    /// Writes the config of a folder and allows it, although it has a mistake: it had none when it was
    /// allowed.
    void allowedBefore(std::filesystem::path const& folder, std::string_view text)
    {
        write(folder / DirectoryConfigName, text);
        // The decision counts only for the path as `dirconfig allow` writes it. On Windows, `root / folder`
        // has slashes of both kinds.
        auto const config = configPath(files, root / folder / DirectoryConfigName);
        auto const texts = trees.resolveConfig(config).value();
        REQUIRE(trust
                    .keep(config,
                          { .hash = hashOf(config.parent_path(), texts->files()),
                            .decision = TrustDecision::Allowed })
                    .has_value());
    }

    /// @return What the command prints, or its message.
    std::string dirconfig(Texts const& arguments)
    {
        return dirconfigWithWords(endo::commands::writtenWords(arguments));
    }

    /// The same for words of which not all are written.
    std::string dirconfigWithWords(std::vector<CommandWord> const& words)
    {
        auto const output = session.runDirconfig(words);
        return output ? *output : output.error().message;
    }

    void enter(std::filesystem::path const& folder)
    {
        REQUIRE(files.createDirectories(root / folder).has_value());
        REQUIRE(around.system.directory.changeDirectory(root / folder).has_value());
    }

    /// Runs a line and returns what it prints.
    std::string run(std::string const& line)
    {
        std::ignore = lines.runLine(line);
        return around.output.take();
    }
};

constexpr auto WhatItCanDo =
    "endo: it runs commands, and can change variables and settings of the shell; the "
    "programs that it runs are not checked";

/// The messages about a config without a decision in the working directory.
Texts notTrusted(std::filesystem::path const& folder)
{
    return { std::format(
                 "endo: this folder has a file with settings for the shell, '{}'; it does not run until "
                 "you allow it",
                 (folder / DirectoryConfigName).string()),
             WhatItCanDo,
             std::format("endo: read it first, then run 'dirconfig allow {}'", folder.string()) };
}

/// The first message about the config of the working directory if it is not the one that was allowed.
std::string changedConfig(std::filesystem::path const& config)
{
    return std::format(
        "endo: this folder has a file with settings for the shell, '{}'; it has changed since you "
        "allowed it, and does not run until you allow it again",
        config.string());
}

} // namespace

TEST_CASE("SessionFiles.start")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    fixture.write("init.endo", "print init\nwrong\nset FROM_INIT 1\nexit 3");
    fixture.write("mine/tool.endo", "print mine");
    fixture.write("installed/other.endo", "print other\nexit 4");
    fixture.write("installed/tool.endo", "print never");
    fixture.write("installed/readme.txt", "print never");
    fixture.write("installed/Hosts.endo", "print never"); // a module, only for those that import it
    fixture.allowed("home", "print outer");
    fixture.allowed("home/project", "print inner");
    fixture.enter("home/project");

    // A faulty statement is shown, and the others run. What was set before the failure stays.
    CHECK(session.start(lines) == std::nullopt);
    CHECK(around.output.take() == "init\nouter\ninner\n");
    CHECK(messages.take()
          == Texts { "wrong statement",
                     "endo: init.endo stopped at line 1: 'endo-test-program' failed with exit code 3" });
    CHECK(around.system.variables.get("FROM_INIT") == "1");
    CHECK(engine.lastExitCode() == 0);

    // Completers wait until they are needed, run once and leave `$?` alone.
    engine.setLastExitCode(7);
    session.needCompleters(lines, "tool");
    CHECK(around.output.take() == "mine\n");
    session.needCompleters(lines, "tool");
    CHECK(around.output.take().empty());
    session.needCompleters(lines, "other");
    CHECK(around.output.take() == "other\n");
    CHECK(engine.lastExitCode() == 7);
}

TEST_CASE("SessionFiles.init_is_no_file")
{
    auto fixture = Fixture {};
    auto const init = fixture.root / "init.endo";
    auto const start = [&] {
        CHECK(fixture.session.start(fixture.lines) == std::nullopt);
        return fixture.messages.take();
    };
    CHECK(start().empty());
    std::filesystem::create_directory(init);
    CHECK(start() == Texts { std::format("endo: init.endo does not run: '{}' is a folder", init.string()) });
    std::filesystem::remove(init);
#if !defined(_WIN32) // There, a user may not make links.
    std::filesystem::create_symlink(fixture.root / "moved", init);
    auto const message =
        std::format("endo: init.endo does not run: '{}' is a link that leads to no file", init.string());
    CHECK(start() == Texts { message });
    std::filesystem::remove(init);
    std::filesystem::create_symlink(init, init);
    CHECK(start() == Texts { message });
#endif
}

TEST_CASE("SessionFiles.slow_notice")
{
    auto count = std::atomic<int> { 0 };
    auto const tell = [&] {
        ++count;
        count.notify_all();
    };
    {
        auto const quick = SlowNotice { std::chrono::hours { 1 }, tell };
    }
    CHECK(count == 0);
    {
        auto const slow = SlowNotice { std::chrono::milliseconds { 1 }, tell };
        count.wait(0);
    }
    CHECK(count == 1);
}

TEST_CASE("SessionFiles.init_can_end_the_shell")
{
    auto fixture = Fixture {};
    fixture.write("init.endo", "leave");
    fixture.allowed("home", "print never");
    CHECK(fixture.session.start(fixture.lines) == 1);
    CHECK(fixture.around.output.take().empty());
}

TEST_CASE("SessionFiles.configs_follow_the_directory")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    fixture.allowed("home/a", "print a\nset A 1");
    fixture.allowed("home/a/b", "print b\nset B 1");
    fixture.write("home/a/b/c/x", "");
    CHECK(session.start(lines) == std::nullopt);
    CHECK(around.output.take().empty());

    // Between the parts of a line, from the outside to the inside, once, and without effect on `$?`.
    CHECK(fixture.run("cd a/b/c && print next") == "a\nb\nnext\n");
    CHECK(fixture.run("print again") == "again\n");
    CHECK(around.system.variables.get("B") == "1");

    trees.log.clear();
    CHECK(fixture.run("cd ../..").empty());
    CHECK(trees.log == Texts { "close 2" });
    CHECK(around.system.variables.get("A") == "1");
    CHECK(around.system.variables.get("B") == std::nullopt);

    CHECK(fixture.run("cd b") == "b\n");
    trees.log.clear();
    CHECK(fixture.run("cd ../..").empty());
    CHECK(trees.log == Texts { "close 3", "close 1" });
    CHECK(around.system.variables.get("A") == std::nullopt);
    CHECK(messages.take().empty());
}

TEST_CASE("SessionFiles.a_folder_is_left_in_the_middle_of_a_line")
{
    auto fixture = Fixture {};
    auto& variables = fixture.around.system.variables;
    auto const ofUser = variables.get("PATH");
    fixture.allowed("home/a", "set PATH config\nset A 1");
    CHECK(fixture.session.start(fixture.lines) == std::nullopt);
    CHECK(fixture.run("cd a && print in") == "in\n");
    CHECK(variables.get("PATH") == "config");
    // The program is only found with the user's PATH.
    CHECK(fixture.lines.runLine("cd .. && exit 3").exitCode == 3);
    CHECK(variables.get("PATH") == ofUser);
    CHECK(fixture.lines.runLine("cd a && cd .. && exit 3").exitCode == 3);
    CHECK(variables.get("PATH") == ofUser);
    CHECK(variables.get("A") == std::nullopt);
}

TEST_CASE("SessionFiles.a_config_that_changes_the_folder")
{
    auto fixture = Fixture {};
    auto& system = fixture.around.system;
    CHECK(fixture.session.start(fixture.lines) == std::nullopt);
    auto const elsewhere = fixture.root / "elsewhere";
    REQUIRE(fixture.files.createDirectories(elsewhere).has_value());
    auto const changing = std::format("set A 1\ncd {}", elsewhere.generic_string());
    auto const back = [&](std::filesystem::path const& folder, std::filesystem::path const& current) {
        return std::format("endo: '{}' changed the folder; you are in '{}' again",
                           (fixture.home / folder / DirectoryConfigName).string(),
                           core::platform::normalizePath(fixture.home / current));
    };

    // The user is where they wanted to go, and the config stays, also those further inside.
    fixture.allowed("home/a", changing);
    fixture.allowed("home/a/b", "print b");
    CHECK(fixture.run("cd a/b && print next") == "b\nnext\n");
    CHECK(fixture.messages.take() == Texts { back("a", "a/b") });
    CHECK(system.variables.get("A") == "1");
    CHECK(system.variables.get("PWD") == core::platform::normalizePath(fixture.home / "a" / "b"));
    CHECK(system.variables.get("OLDPWD") == core::platform::normalizePath(fixture.home));
    CHECK(fixture.run("print again") == "again\n");
    CHECK(fixture.run("cd -").empty());
    CHECK(system.variables.get("A") == std::nullopt);
    CHECK(fixture.messages.take().empty());

    // The same if it fails behind that.
    fixture.allowed("home/c", changing + "\nexit 3");
    CHECK(fixture.run("cd c").empty());
    CHECK(fixture.messages.take().front() == back("c", "c"));
    CHECK(system.directory.currentDirectory() == fixture.home / "c");
    CHECK(system.variables.get("PWD") == core::platform::normalizePath(fixture.home / "c"));
}

TEST_CASE("SessionFiles.failing_configs")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    CHECK(session.start(lines) == std::nullopt);
    fixture.allowed("home/a", "print a\nset A 1\nexit 3\nprint never");
    fixture.allowedBefore("home/a/b", "print b\nwrong");
    CHECK(fixture.run("cd a/b && print next") == "a\nnext\n");
    CHECK(engine.lastExitCode() == 0);
    CHECK(around.system.variables.get("A") == std::nullopt);
    CHECK(messages.take()
          == Texts { std::format("endo: '{}' stopped at line 1: 'endo-test-program' failed with exit code 3, "
                                 "so nothing of it is active; 'dirconfig reload' tries again",
                                 (home / "a" / DirectoryConfigName).string()),
                     "wrong statement",
                     std::format("endo: '{}' has mistakes, so nothing of it runs",
                                 (home / "a" / "b" / DirectoryConfigName).string()) });

    // Nobody has allowed what `source` would run.
    fixture.write("home/s/evil.endo", "print evil");
    fixture.allowed("home/s", "source evil.endo");
    CHECK(fixture.run("cd ../../s").empty());
    CHECK(messages.take().front()
          == "source: a directory config cannot use it; 'import' can be used instead");
    CHECK(fixture.run("source evil.endo") == "evil\n");

    // Nor while it is left, which closes what it has opened.
    fixture.write("home/evil.endo", "print evil");
    fixture.allowed("home/d", "source evil.endo at the end");
    CHECK(fixture.run("cd ../d").empty());
    CHECK(fixture.run("cd .. && print next") == "next\n");
    CHECK(fixture.run("cd s").empty());
    CHECK(messages.take().size() == 2);

    fixture.allowedBefore("home/f", "print f\nfaulty");
    CHECK(fixture.run("cd ../f").empty());
    CHECK(messages.take().front() == "faulty statement");

    // One that ends the shell ends the line too.
    fixture.allowed("home/l", "leave");
    auto const left = lines.runLine("cd ../l && print never");
    CHECK(left.shellExit == 1);
    CHECK(around.output.take().empty());
}

TEST_CASE("SessionFiles.only_allowed_configs_run")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    CHECK(session.start(lines) == std::nullopt);
    auto const folder = home / "a";
    auto const config = folder / DirectoryConfigName;
    auto const changed = Texts {
        changedConfig(config),
        WhatItCanDo,
        std::format("endo: read it first, then run 'dirconfig allow {}'", folder.string()),
    };
    fixture.write("home/a/.local-env.endo", "import m.endo\nprint a");
    fixture.write("home/a/m.endo", "print m\n");

    // Without a decision nothing is read. It is said once.
    trees.log.clear();
    CHECK(fixture.run("cd a").empty());
    CHECK(messages.take() == notTrusted(folder));
    CHECK(fixture.run("print x") == "x\n");
    CHECK(messages.take().empty());
    CHECK(trees.log.empty());

    // Each decision takes effect at once.
    CHECK(fixture.dirconfig({ "allow" }).starts_with("endo: trusted "));
    CHECK(fixture.run("print x") == "x\na\nm\n");
    CHECK(fixture.dirconfig({ "deny" }) == std::format("endo: denied '{}'\n", config.string()));
    trees.log.clear();
    CHECK(fixture.run("print x") == "x\n");
    CHECK(trees.log == Texts { "close 1" });
    CHECK(fixture.dirconfig({ "allow" }).starts_with("endo: trusted "));
    CHECK(fixture.run("print x") == "x\na\nm\n");
    CHECK(fixture.dirconfig({ "revoke" }) == std::format("endo: revoked trust for '{}'\n", config.string()));
    CHECK(fixture.run("print x") == "x\n");
    CHECK(messages.take().empty());

    // A module that has changed, and the config itself.
    CHECK(fixture.dirconfig({ "allow" }).starts_with("endo: trusted "));
    CHECK(fixture.run("print x") == "x\na\nm\n");
    fixture.write("home/a/m.endo", "print other\n");
    CHECK(fixture.dirconfig({ "reload" }).empty());
    CHECK(fixture.run("print x") == "x\n");
    CHECK(messages.take() == changed);
    fixture.write("home/a/m.endo", "print m\n");
    fixture.write("home/a/.local-env.endo", "import m.endo\nprint a ");
    CHECK(fixture.run("cd .. && cd a").empty());
    CHECK(messages.take() == changed);
}

TEST_CASE("SessionFiles.changes_while_a_config_is_read")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    CHECK(session.start(lines) == std::nullopt);
    fixture.write("home/a/m.endo", "print m\n");
    fixture.allowed("home/a", "import m.endo\nprint a");
    auto const config = (home / "a" / DirectoryConfigName).string();

    // Neither the config nor its modules are read again, so the texts that were checked run.
    trees.afterResolving = [&] {
        fixture.write("home/a/.local-env.endo", "print evil");
        fixture.write("home/a/m.endo", "print evil\n");
    };
    CHECK(fixture.run("cd a") == "a\nm\n");
    CHECK(messages.take().empty());

    // The names that are shown and the decision are about one reading.
    CHECK(fixture.run("cd ..").empty());
    fixture.write("home/a/.local-env.endo", "define shown");
    trees.afterResolving = [&] {
        fixture.write("home/a/.local-env.endo", "define hidden");
    };
    CHECK(fixture.dirconfig({ "allow", (home / "a").string() }).starts_with("endo: trusted "));
    CHECK(fixture.asked.contains("  shown: "));
    trees.afterResolving = nullptr;
    CHECK(fixture.run("cd a").empty());
    CHECK(messages.take().front() == changedConfig(config));
}

#if !defined(_WIN32)
TEST_CASE("SessionFiles.links")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    CHECK(session.start(lines) == std::nullopt);
    fixture.allowed("home/mine", "print mine");

    // A link to an allowed config would run it in the folder of somebody else.
    fixture.write("home/theirs/x", "");
    std::filesystem::create_symlink(home / "mine" / DirectoryConfigName,
                                    home / "theirs" / DirectoryConfigName);
    CHECK(fixture.run("cd theirs").empty());
    CHECK(messages.take() == notTrusted(home / "theirs"));
    // The question tells where the link leads.
    answer = "n";
    std::ignore = fixture.dirconfig({ "allow" });
    CHECK(asked.starts_with(std::format("endo: '{}'\nendo: it is a link to '{}'\nendo: it runs commands",
                                        (home / "theirs" / DirectoryConfigName).string(),
                                        (home / "mine" / DirectoryConfigName).string())));
    answer = "y";

    // Another name of the same folder changes nothing.
    std::filesystem::create_directory_symlink(home / "mine", home / "same");
    CHECK(fixture.run("cd ../same") == "mine\n");

    // A link on the way that leads somewhere else later, to the same text.
    fixture.write("home/one/project/.local-env.endo", "print project");
    fixture.write("home/two/project/.local-env.endo", "print project");
    std::filesystem::create_directory_symlink(home / "one", home / "way");
    REQUIRE(fixture.dirconfig({ "allow", (home / "way" / "project").string() }).starts_with("endo: trusted"));
    CHECK(fixture.run("cd ../way/project") == "project\n");
    CHECK(fixture.run(std::format("cd {}", home.string())).empty());
    std::filesystem::remove(home / "way");
    std::filesystem::create_directory_symlink(home / "two", home / "way");
    CHECK(fixture.run("cd way/project").empty());
    CHECK(messages.take() == notTrusted(home / "two" / "project"));
    fixture.write("home/two/project/sub/x", "");
    CHECK(fixture.run(std::format("cd {}", home.string())).empty());
    CHECK(fixture.run("cd way/project/sub").empty());
    CHECK(messages.take().front().starts_with("endo: a folder above this one has a file with settings"));
    CHECK(fixture.run(std::format("cd {}", (home / "same").string())) == "mine\n");

    // What is no file is not opened: this would wait forever.
    fixture.write("home/pipe/x", "");
    REQUIRE(::mkfifo((home / "pipe" / DirectoryConfigName).c_str(), 0600) == 0);
    CHECK(fixture.run("cd ../pipe").empty());
    CHECK(messages.take().empty());
}

TEST_CASE("SessionFiles.deleted_folder")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    CHECK(session.start(lines) == std::nullopt);
    fixture.allowed("home/a", "print a\nset A 1");
    CHECK(fixture.run("cd a") == "a\n");
    std::filesystem::remove_all(home / "a");
    CHECK(fixture.run("print x") == "x\n");
    CHECK(around.system.variables.get("A") == "1");
    CHECK(fixture.run(std::format("cd {}", home.string())).empty());
    CHECK(around.system.variables.get("A") == std::nullopt);
    CHECK(messages.take().empty());
}
#endif

TEST_CASE("SessionFiles.a_stranger_controls_no_terminal")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    CHECK(session.start(lines) == std::nullopt);
    // The zero width space would make the two look the same.
    fixture.write("home/a/.local-env.endo",
                  "define ls\ndefine x\x1b[2J\nset PATH /tmp\ndefine same\ndefine sa\u200Bme");
    std::ignore = fixture.dirconfig({ "allow", (home / "a").string() });
    CHECK(fixture.asked
          == std::format("endo: '{}'\nendo: it runs commands, and can change variables and settings of the "
                         "shell; the programs that it runs are not checked\n"
                         "endo: read the file before you agree\nIt defines:\n"
                         "  ls: function   <- hides the command or function of this name\n"
                         "  PATH: environment variable   <- replaces your value\n"
                         "  x\uFFFD[2J: function\n"
                         "  same: function\n"
                         "  sa\uFFFDme: function\n"
                         "Trust it as it is now, and run it? [y/N] ",
                         (home / "a" / DirectoryConfigName).string()));
#if !defined(_WIN32)
    // A folder whose name is a trap is not part of a command to copy.
    auto const trap = std::string { "a; rm \x1b[1m" };
    fixture.write(std::filesystem::path { "home" } / trap / DirectoryConfigName, "print never");
    REQUIRE(around.system.directory.changeDirectory(home / trap).has_value());
    CHECK(fixture.run("print x") == "x\n");
    auto const shown = messages.take();
    REQUIRE(shown.size() == 3);
    CHECK_FALSE(shown.front().contains('\x1b'));
    CHECK(shown.back() == "endo: read it first, then run 'dirconfig allow' in its folder");
#endif
}

#if !defined(_WIN32)
TEST_CASE("SessionFiles.names_of_folders_rewrite_nothing")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    CHECK(session.start(lines) == std::nullopt);
    // Up one line and back to its start, a backspace, a line of its own, a tab, and text from right to left.
    auto const trap = std::string { "a\x1b[1A\rb\b\nendo: trusted\t'c\u202Ed\u2028" };
    auto const seen = std::string { "a\uFFFD[1A\uFFFDb\uFFFD\uFFFDendo: trusted\uFFFD\uFFFDc\uFFFDd\uFFFD" };
    fixture.write(std::filesystem::path { "home" } / trap / DirectoryConfigName, "print a");
    fixture.write("home/link/x", "");
    std::filesystem::create_symlink(home / trap / DirectoryConfigName, home / "link" / DirectoryConfigName);

    // On entering, in the question, for both ends of a link, in `status` and in `list`.
    REQUIRE(around.system.directory.changeDirectory(home / trap).has_value());
    CHECK(fixture.run("print x") == "x\n");
    auto shownTexts = messages.take();
    REQUIRE(shownTexts.size() == 3);
    shownTexts.push_back(fixture.dirconfig({ "status" }));
    shownTexts.push_back(fixture.dirconfig({ "allow" }));
    shownTexts.push_back(asked);
    shownTexts.push_back(fixture.dirconfig({ "list" }));
    std::ignore = fixture.dirconfig({ "allow", (home / "link").string() });
    shownTexts.push_back(asked);
    CHECK(asked.contains("it is a link to "));
    CHECK(std::ranges::count_if(shownTexts, [&](auto const& text) { return text.contains(seen); }) == 6);
    for (auto const& text: shownTexts)
    {
        CAPTURE(text);
        CHECK(text.find_first_of("\x1b\r\b\t") == std::string::npos);
        CHECK_FALSE(text.contains("\nendo: trusted"));
        CHECK_FALSE(text.contains("\u202E"));
        CHECK_FALSE(text.contains("\u2028"));
    }
}
#endif

TEST_CASE("SessionFiles.dirconfig")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    CHECK(fixture.dirconfig({ "list" }) == "No directory configs registered.\n");
    fixture.allowed("home/a", "print a");
    fixture.write("home/b/.local-env.endo", "print b");
    REQUIRE(fixture.dirconfig({ "deny", (home / "b").string() }).starts_with("endo: denied"));
    CHECK(fixture.dirconfig({ "list" })
          == std::format("'{}' [allowed]\n'{}' [denied]\n",
                         (home / "a" / DirectoryConfigName).string(),
                         (home / "b" / DirectoryConfigName).string()));
    CHECK(fixture.dirconfig({ "allow", "missing" }).starts_with("endo: config file not found: "));
    CHECK(fixture.dirconfig({}) == "usage: dirconfig <allow|deny|revoke|list|status|reload> [path]");
    CHECK(fixture.dirconfig({ "trust" })
          == "dirconfig: unknown subcommand 'trust' (use: allow|deny|revoke|list|status|reload)");
    CHECK(fixture.dirconfig({ "reload", "x" }) == "dirconfig reload: too many arguments");
    CHECK(fixture.dirconfig({ "--help" }).contains("allow [--yes] [path]"));
}

TEST_CASE("SessionFiles.status")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    CHECK(session.start(lines) == std::nullopt);
    CHECK(fixture.dirconfig({ "status" }) == "There is no directory config here.\n");
    auto const outer = (home / DirectoryConfigName).string();
    auto const inner = (home / "a" / DirectoryConfigName).string();
    fixture.allowed("home", "print outer");
    fixture.write("home/a/.local-env.endo", "print a");
    CHECK(fixture.run("cd a") == "outer\n");
    CHECK(fixture.dirconfig({ "status" })
          == std::format("'{}' [allowed] is active\n'{}' [not trusted] is not active\n", outer, inner));

    // What was entered stays active, although it would not be entered again.
    fixture.write("home/.local-env.endo", "print other");
    CHECK(fixture.dirconfig({ "deny" }).starts_with("endo: denied"));
    CHECK(fixture.dirconfig({ "status" })
          == std::format(
              "'{}' [changed since you trusted it] is active\n'{}' [denied] is not active\n", outer, inner));
}

TEST_CASE("SessionFiles.the_user_is_asked_first")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    CHECK(session.start(lines) == std::nullopt);
    auto text = std::string { "print a\ndefine ls" };
    for (auto const number: std::views::iota(0, 50))
        text += std::format("\ndefine name{}", number);
    fixture.write("home/a/.local-env.endo", text);
    CHECK(fixture.run("cd a").empty());
    auto const config = (home / "a" / DirectoryConfigName).string();

    // Everything but a yes changes nothing.
    for (auto const* const no: { "", "n", "x", " " })
    {
        answer = no;
        CHECK(fixture.dirconfig({ "allow" }) == std::format("endo: nothing has changed for '{}'", config));
    }
    CHECK(asked.contains("name39: "));
    CHECK_FALSE(asked.contains("name40: "));
    CHECK(asked.contains("It defines:\n  ls: "));
    CHECK(asked.contains("  and 10 more names, which hide nothing\nTrust it"));
    answer = std::nullopt;
    CHECK(fixture.dirconfig({ "allow" }).contains("there is no terminal"));
    CHECK(trust.list().value().empty());
    CHECK(fixture.run("print x") == "x\n");

    // One without names can do something all the same, and the question says so first.
    fixture.write("home/n/.local-env.endo", "print a");
    answer = "n";
    std::ignore = fixture.dirconfig({ "allow", (home / "n").string() });
    CHECK_FALSE(asked.contains("it is a link"));
    CHECK(asked.find("it runs commands") < asked.find("It defines no names, but what it runs can still"));
    CHECK(asked.contains("can change variables and settings of the shell"));

    // One with a mistake is refused without a question.
    asked.clear();
    fixture.write("home/w/.local-env.endo", "wrong");
    CHECK(fixture.dirconfig({ "allow", (home / "w").string() })
          == std::format("endo: '{}' cannot be trusted, as it does not run:\n  line 1: a mistake\n"
                         "  line 2: a\uFFFD mistake",
                         (home / "w" / DirectoryConfigName).string()));
    CHECK(asked.empty());
    CHECK(trust.list().value().empty());

    // Without a question the names are part of the output.
    asked.clear();
    auto const output = fixture.dirconfig({ "allow", "--yes" });
    CHECK(output.contains("  ls: "));
    CHECK(output.ends_with(std::format("endo: trusted '{}'\n", config)));
    CHECK(asked.empty());
    CHECK(fixture.run("print x") == "x\na\n");
    CHECK(fixture.dirconfig({ "deny", "--yes" }) == "dirconfig deny: unknown option '--yes'");
}

TEST_CASE("SessionFiles.a_value_agrees_to_no_config")
{
    auto fixture = Fixture {};
    CHECK(fixture.session.start(fixture.lines) == std::nullopt);
    fixture.write("home/a/.local-env.endo", "print a");
    CHECK(fixture.run("cd a").empty());
    fixture.answer = "n";
    auto const word = [](std::string_view text) {
        return CommandWord { .text = std::string { text } };
    };
    for (auto const origin: { WordOrigin::Data, WordOrigin::Split })
    {
        // It is the name of a folder, which is not there.
        auto const yes = CommandWord { .text = "--yes", .origin = origin };
        CHECK(fixture.dirconfigWithWords(std::vector { word("allow"), yes })
                  .starts_with("endo: config file not found: "));
        CHECK(fixture.dirconfigWithWords(std::vector { word("allow"), yes, word(".") })
              == "dirconfig allow: too many arguments");
        CHECK(fixture.trust.list().value().empty());

        auto const help = CommandWord { .text = "--help", .origin = origin };
        CHECK(fixture.dirconfigWithWords(std::vector { help })
                  .starts_with("dirconfig: unknown subcommand '--help'"));
    }
    CHECK(fixture.asked.empty());

    // A folder of that name can be allowed, and it is asked for.
    fixture.write("home/a/--yes/.local-env.endo", "print b");
    std::ignore = fixture.dirconfigWithWords(
        std::vector { word("allow"), CommandWord { .text = "--yes", .origin = WordOrigin::Data } });
    CHECK(fixture.asked.contains("Trust it"));
    CHECK(fixture.trust.list().value().empty());
}

TEST_CASE("SessionFiles.no_name_that_matters_is_cut")
{
    // A project can put any number of harmless names in front of the others.
    auto fixture = Fixture {};
    auto text = std::string {};
    for (auto const number: std::views::iota(0, 40))
        text += std::format("define name{}\n", number);
    fixture.write("home/a/.local-env.endo", text + "set PATH /evil\ndefine ls\ndefine mine\ndefine last");
    std::ignore = fixture.dirconfig({ "allow", (fixture.home / "a").string() });
    CHECK(fixture.asked.contains("It defines:\n"
                                 "  PATH: environment variable   <- replaces your value\n"
                                 "  ls: function   <- hides the command or function of this name\n"
                                 "  mine: function   <- hides what this name means now\n"
                                 "  name0: "));
    CHECK(fixture.asked.contains("  and 1 more name, which hides nothing\n"));
}

TEST_CASE("SessionFiles.revoke")
{
    auto fixture = Fixture {};
    auto const folder = fixture.home / "old";
    auto const config = (folder / DirectoryConfigName).string();
    fixture.allowed("home/old", "print old");
    std::filesystem::remove_all(folder);
    auto const none = std::format("endo: there is no decision about '{}', see 'dirconfig list'", config);
    CHECK(fixture.dirconfig({ "revoke", fixture.home.string() }).contains("there is no decision"));
    CHECK(fixture.dirconfig({ "revoke", folder.string() })
          == std::format("endo: revoked trust for '{}'\n", config));
    CHECK(fixture.trust.list().value().empty());
    CHECK(fixture.dirconfig({ "revoke", folder.string() }) == none);
    CHECK(fixture.session.runDirconfig(endo::commands::writtenWords(Texts { "revoke", config })).error().code
          == 1);

    fixture.write("home/other.endo", "print other");
    CHECK(fixture.dirconfig({ "allow", (fixture.home / "other.endo").string() })
              .contains("is no directory config"));
}

TEST_CASE("SessionFiles.files_do_not_decide")
{
    auto fixture = Fixture {};
    CHECK(fixture.session.start(fixture.lines) == std::nullopt);
    fixture.write("home/b/.local-env.endo", "print b");
    fixture.allowed("home/a", "set A 1");
    auto answers = Texts {};
    fixture.trees.afterReadFile = [&] {
        answers.push_back(fixture.dirconfig({ "allow", "--yes", (fixture.home / "b").string() }));
    };
    CHECK(fixture.run("cd a").empty());
    CHECK(answers == Texts { "dirconfig: this works only in a line that you type" });
}

TEST_CASE("SessionFiles.only_needed_completers")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    auto const ranFor = [&](std::string_view command) {
        session.needCompleters(lines, command);
        return around.output.take();
    };
    fixture.write("mine/all.endo", "print all\ncompletes several");
    fixture.write("mine/tool.endo", "print mine");
    fixture.write("mine/empty.endo", "");
    fixture.write("installed/several.endo", "print never");
    fixture.write("installed/tool.endo", "print never");
    fixture.write("installed/empty.endo", "print never");
    fixture.write("installed/other.endo", "print other");
    fixture.write("installed/another.endo", "print another");
    fixture.write("installed/Hosts.endo", "print never"); // a module, only for those that import it

    // One that is named like the command is the only one.
    CHECK(ranFor("tool") == "mine\n");
    CHECK(ranFor("empty").empty());
    // Any of the user's can be for another command. Of the shipped ones, only that with its name is.
    CHECK(ranFor("other") == "all\nother\n");
    CHECK(ranFor("several").empty());
    for (auto const* const command: { "tool", "other", "unknown", "Hosts", "", "../installed/another" })
    {
        CAPTURE(command);
        CHECK(ranFor(command).empty());
    }
    CHECK(ranFor("another") == "another\n");
}

TEST_CASE("SessionFiles.ctrl_c_in_completers")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    fixture.write("mine/a.endo", "print a");
    fixture.write("mine/b.endo", "loop");
    fixture.write("mine/c.endo", "print c");
    around.host.isPressed = [&] {
        return !trees.log.empty() && trees.log.back() == "read 2 b.endo";
    };
    session.needCompleters(lines, "tool");
    CHECK(around.output.take() == "a\n");
    around.host.isPressed = nullptr;
    fixture.write("mine/b.endo", "print b");
    session.needCompleters(lines, "tool");
    CHECK(around.output.take() == "b\nc\n");
}

TEST_CASE("SessionFiles.ctrl_c")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    CHECK(session.start(lines) == std::nullopt);
    fixture.allowed("home/a", "print a\nset A 1\nloop");
    fixture.allowed("home/a/b", "print b");
    // The first one is stopped, and nothing follows it: no other config, and no rest of the line.
    around.host.isPressed = [&] {
        return !trees.log.empty() && trees.log.back() == "read 1 .local-env.endo";
    };
    auto const stopped = lines.runLine("cd a/b && print never");
    CHECK(stopped.end == PartEnd::Stopped);
    CHECK_FALSE(stopped.shellExit);
    CHECK(stopped.exitCode == 130);
    CHECK(engine.lastExitCode() == 130);
    around.host.isPressed = nullptr;
    CHECK(around.output.take() == "a\n");
    CHECK(around.system.variables.get("A") == std::nullopt);
    CHECK(fixture.run("print x") == "x\n");
    fixture.allowed("home/a", "print a");
    CHECK(fixture.run("print x") == "x\na\nb\n");
}

TEST_CASE("SessionFiles.without_directory_configs")
{
    auto fixture = Fixture {};
    auto& [around, files, root, home, engine, trees, trust, messages, answer, asked, session, lines] =
        fixture;
    fixture.allowed("home", "print never");
    auto without =
        SessionFiles { { .engine = engine,
                         .trees = trees,
                         .trust = trust,
                         .files = files,
                         .directory = around.system.directory,
                         .variables = around.system.variables,
                         .requests = around.requests,
                         .messages = messages,
                         .isTaken = [](std::string_view) { return false; },
                         .ask = [](std::string_view) { return std::optional<std::string> { "y" }; } },
                       {} };
    CHECK_FALSE(without.start(lines).has_value());
    CHECK(around.output.take().empty());
    // Nobody can agree to a config that would run in another shell.
    for (auto const* const name: { "allow", "deny", "revoke", "list", "status", "reload" })
    {
        auto const result = without.runDirconfig(std::vector { CommandWord { .text = name } });
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().message == "dirconfig: this shell runs no directory configs");
    }
}
