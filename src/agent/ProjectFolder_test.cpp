// SPDX-License-Identifier: Apache-2.0
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <agent/CommandSafetyAnalyzer.hpp>
#include <agent/ProjectFolder.hpp>
#include <agent/tools/EditFileTool.hpp>
#include <agent/tools/GlobTool.hpp>
#include <agent/tools/GrepTool.hpp>
#include <agent/tools/ListDirectoryTool.hpp>
#include <agent/tools/ReadFileTool.hpp>
#include <agent/tools/SearchTool.hpp>
#include <agent/tools/WriteFileTool.hpp>

using namespace endo::agent;

namespace
{

/// A home with a key and a project.
struct Computer
{
    Computer()
    {
        std::filesystem::create_directories(home / ".ssh");
        std::filesystem::create_directories(folder / "src");
        std::ofstream { home / ".ssh" / "key" } << "hidden\n";
        std::ofstream { folder / "src" / "main.cpp" } << "visible\n";
    }

    /// @return Whether the system lets us make a symbolic link in the project.
    [[nodiscard]] bool link(std::filesystem::path const& target, std::string_view name) const
    {
        auto error = std::error_code {};
        std::filesystem::create_symlink(target, folder / name, error);
        return !error;
    }

    [[nodiscard]] ProjectFolder project() const { return ProjectFolder { folder, home }; }

    [[nodiscard]] ToolRisk riskOf(std::string_view line) const
    {
        return CommandSafetyAnalyzer::classify(
                   line,
                   { .meaningOf = [](std::string_view) { return NameMeaning::Command; },
                     .project = project() })
            .risk;
    }

    core::testing::ScopedTempDir temporary { "endo-project" };
    std::filesystem::path home = temporary.path() / "home";
    std::filesystem::path folder = home / "project";
};

} // namespace

TEST_CASE("ProjectFolder.places", "[agent][permissions]")
{
    auto const computer = Computer {};
    auto const project = computer.project();
    for (auto const* const path:
         { ".", "", "src", "src/main.cpp", "new/file", "src/../x", "...", "git", "a.git" })
    {
        CAPTURE(path);
        CHECK(project.placeOf(path) == PathPlace::Inside);
    }
    for (auto const* const path:
         { "..", "../project2/x", "../.ssh/key", "src/../../.ssh/key", "/", "/etc/passwd" })
    {
        CAPTURE(path);
        CHECK(project.placeOf(path) == PathPlace::Outside);
    }
    CHECK(project.placeOf(computer.folder / "src") == PathPlace::Inside);
    CHECK(project.placeOf(std::string { "src\0/../../..", 13 }) == PathPlace::Outside);
}

TEST_CASE("ProjectFolder.files_that_programs_obey", "[agent][permissions]")
{
    auto const computer = Computer {};
    // In a worktree, `.git` is a file.
    std::ofstream { computer.folder / ".git" } << "gitdir: elsewhere\n";
    auto const project = computer.project();
    for (auto const* const path: { ".git",
                                   ".git/config",
                                   ".GIT/config",
                                   ".git/hooks/pre-commit",
                                   "src/../.git/config",
                                   "modules/x/.Git/config",
                                   ".git./config",
                                   ".git /config",
                                   ".git::$INDEX_ALLOCATION/config",
                                   "GIT~1/config",
                                   ".g\u200cit/config",
                                   "HEAD",
                                   ".local-env.endo",
                                   "src/.local-env.endo",
                                   "init.endo",
                                   ".envrc",
                                   ".gitattributes",
                                   "src/.GitAttributes",
                                   ".gitmodules",
                                   ".vscode/tasks.json",
                                   ".idea/x",
                                   ".claude/settings.json",
                                   ".mcp.json" })
    {
        CAPTURE(path);
        CHECK(project.placeOf(path) == PathPlace::Protected);
    }
    CHECK(ProjectFolder { computer.folder / ".git" / "hooks", computer.home }.placeOf("x")
          != PathPlace::Inside);
}

TEST_CASE("ProjectFolder.links", "[agent][permissions]")
{
    auto const computer = Computer {};
    std::filesystem::create_directory(computer.folder / ".git");
    if (!computer.link(computer.home / ".ssh", "keys"))
        SKIP("no symbolic links here");
    REQUIRE(computer.link(computer.home / "missing", "nowhere"));
    REQUIRE(computer.link("round", "round"));
    REQUIRE(computer.link(".git", "harmless"));
    REQUIRE(computer.link("src", "sources"));
    auto const project = computer.project();
    CHECK(project.placeOf("keys") == PathPlace::Outside);
    CHECK(project.placeOf("keys/key") == PathPlace::Outside);
    CHECK(project.placeOf("keys/new") == PathPlace::Outside);
    CHECK(project.placeOf("nowhere") == PathPlace::Outside);
    CHECK(project.placeOf("nowhere/x") == PathPlace::Outside);
    CHECK(project.placeOf("round") == PathPlace::Outside);
    CHECK(project.placeOf("harmless/config") == PathPlace::Protected);
    CHECK(project.placeOf("sources/main.cpp") == PathPlace::Inside);
    // The project itself can be reached by a link.
    std::filesystem::create_directory_symlink(computer.folder, computer.home / "short");
    CHECK(ProjectFolder { computer.home / "short", computer.home }.placeOf(computer.folder / "x")
          == PathPlace::Inside);
}

TEST_CASE("ProjectFolder.home_is_no_project", "[agent][permissions]")
{
    auto const computer = Computer {};
    CHECK(ProjectFolder { computer.home, computer.home }.placeOf("x") == PathPlace::Outside);
    CHECK(ProjectFolder { computer.temporary.path(), computer.home }.placeOf("x") == PathPlace::Outside);
    CHECK(ProjectFolder { computer.folder, std::nullopt }.placeOf("x") == PathPlace::Outside);
    CHECK(placeOfWord(std::nullopt, "x") == PathPlace::Outside);
}

TEST_CASE("ProjectFolder.file_tools", "[agent][permissions]")
{
    auto const computer = Computer {};
    auto const project = computer.project();
    auto const at = [](std::filesystem::path const& path) {
        return nlohmann::json { { "path", path.generic_string() } };
    };
    auto const checkReader = [&](FileTool const& tool) {
        CAPTURE(tool.name());
        CHECK(tool.classifyRisk(at("src")) == ToolRisk::ReadOnly);
        CHECK(tool.classifyRisk(at(".git/config")) == ToolRisk::ReadOnly);
        CHECK(tool.classifyRisk(nlohmann::json::object()) == ToolRisk::ReadOnly);
        CHECK(tool.classifyRisk(at(computer.home / ".ssh" / "key")) == ToolRisk::Unknown);
        CHECK(tool.classifyRisk(at("../.ssh")) == ToolRisk::Unknown);
    };
    checkReader(ReadFileTool { project });
    checkReader(GlobTool { project });
    checkReader(GrepTool { project });
    checkReader(SearchTool { project });
    checkReader(ListDirectoryTool { project });
    CHECK(ReadFileTool {}.classifyRisk(at("src")) == ToolRisk::Unknown);

    auto const checkWriter = [&](FileTool const& tool) {
        CAPTURE(tool.name());
        CHECK(tool.classifyRisk(at("src/new.cpp")) == ToolRisk::Mutating);
        CHECK(tool.classifyRisk(at(".git/config")) == ToolRisk::Unknown);
        CHECK(tool.classifyRisk(at(".envrc")) == ToolRisk::Unknown);
        CHECK(tool.classifyRisk(at("../.bashrc")) == ToolRisk::Unknown);
        CHECK(tool.classifyRisk(at(computer.home / ".config" / "endo" / "init.endo")) == ToolRisk::Unknown);
    };
    checkWriter(WriteFileTool { project });
    checkWriter(EditFileTool { project });

    auto const target = std::filesystem::weakly_canonical(computer.home / ".bashrc");
    CHECK(WriteFileTool { project }.noteForUser(at("../.bashrc")).contains(target.string()));
    CHECK(WriteFileTool { project }.noteForUser(at(target)).empty());
}

TEST_CASE("ProjectFolder.searches_do_not_follow_links", "[agent][permissions]")
{
    auto const computer = Computer {};
    if (!computer.link(computer.home / ".ssh" / "key", "key.txt"))
        SKIP("no symbolic links here");
    auto const project = computer.project();
    auto const arguments = [&](std::string const& pattern) {
        return nlohmann::json { { "path", computer.folder.generic_string() }, { "pattern", pattern } };
    };
    auto grep = GrepTool { project };
    auto search = SearchTool { project };
    for (auto* const tool: { static_cast<FileTool*>(&grep), static_cast<FileTool*>(&search) })
    {
        CAPTURE(tool->name());
        auto const found = tool->execute(arguments("visible"));
        REQUIRE(found.has_value());
        CHECK(found->content.contains("main.cpp"));
        auto const hidden = tool->execute(arguments("hidden"));
        CHECK((!hidden.has_value() || !hidden->content.contains("key.txt")));
    }
}

TEST_CASE("ProjectFolder.commands_that_read", "[agent][permissions]")
{
    auto const computer = Computer {};
    auto const key = (computer.home / ".ssh" / "key").generic_string();
    for (auto const& line: std::vector<std::string> {
             "cat " + key,
             "cat ~/.ssh/key",
             "cat '~/.ssh/key'",
             "cat ../.ssh/key",
             "cat src/../../.ssh/key",
             "cat src/main.cpp " + key,
             "cat ../.ssh/*",
             "cat */../../.ssh/key",
             "cat **",
             "head -n 5 ../.ssh/key",
             "tail ../.ssh/key",
             "grep -r x ..",
             "grep -R x .",
             "grep -nR x .",
             "grep --deref x .",
             "grep -f../.ssh/key x",
             "grep --file=../.ssh/key x",
             "ls ..",
             "ls -L",
             "find .. -name key",
             "find -L . -name key",
             "rg -L x",
             "rg --follow x",
             "fd --follow x",
             "diff /dev/null ../.ssh/key",
             "diff -r a b",
             "wc -c ../.ssh/key",
             "sort ../.ssh/key",
             "jq . ../x.json",
             "stat ../x",
             "echo ../.ssh/*",
             "echo ~",
             "ls src | cat ../.ssh/key",
             "/usr/bin/cat ../.ssh/key",
         })
    {
        CAPTURE(line);
        CHECK(computer.riskOf(line) == ToolRisk::Unknown);
    }
    for (auto const* const line: { "cat src/main.cpp",
                                   "cat src/*.cpp",
                                   "cat .git/config",
                                   "grep -rn main src",
                                   "grep -rn 'a.*b' src",
                                   "ls -la src/..",
                                   "echo a/b /etc 1=2",
                                   "find . -name '*.cpp'" })
    {
        CAPTURE(line);
        CHECK(computer.riskOf(line) == ToolRisk::ReadOnly);
    }
}

TEST_CASE("ProjectFolder.commands_and_links", "[agent][permissions]")
{
    auto const computer = Computer {};
    if (!computer.link(computer.home / ".ssh" / "key", "notes"))
        SKIP("no symbolic links here");
    CHECK(computer.riskOf("cat notes") == ToolRisk::Unknown);
    CHECK(computer.riskOf("cat *") == ToolRisk::Unknown);
    CHECK(computer.riskOf("grep -fnotes src/main.cpp") == ToolRisk::Unknown);
    CHECK(computer.riskOf("cp src/main.cpp notes") == ToolRisk::Unknown);
    CHECK(computer.riskOf("cat src/main.cpp") == ToolRisk::ReadOnly);
}

TEST_CASE("ProjectFolder.commands_that_change", "[agent][permissions]")
{
    auto const computer = Computer {};
    for (auto const* const line: { "cp x .git/config",
                                   "cp x .GIT/config",
                                   "mv x .envrc",
                                   "mkdir -p .vscode",
                                   "touch .git/hooks/pre-commit",
                                   "ln -s ../.ssh keys",
                                   "ln -s .git harmless",
                                   "cp -t.git x",
                                   "cp --target-directory=.git x",
                                   "install x ../.bashrc",
                                   "gcc -o ../x x.c",
                                   "make DESTDIR=/usr install",
                                   "make -C .. all",
                                   "cp x ~/.bashrc",
                                   "tar xf x.tar",
                                   "unzip x.zip",
                                   "patch -i x.patch" })
    {
        CAPTURE(line);
        CHECK(computer.riskOf(line) == ToolRisk::Unknown);
    }
    for (auto const* const line:
         { "cp src/main.cpp src/x", "mkdir -p a/b", "gcc -O2 -o x src/main.cpp", "make -j8" })
    {
        CAPTURE(line);
        CHECK(computer.riskOf(line) == ToolRisk::Mutating);
    }
}
