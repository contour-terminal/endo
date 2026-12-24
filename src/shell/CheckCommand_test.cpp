// SPDX-License-Identifier: Apache-2.0
#include <shell/CheckCommand.hpp>
#include <shell/ModuleFolders.hpp>

#include <core/platform/FileSystem.hpp>
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/testing/Environment.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <filesystem>
#include <format>
#include <ostream>
#include <ranges>
#include <sstream>
#include <streambuf>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

using namespace endo::check;
using core::platform::testing::InMemoryFileSystem;
using core::testing::FakeEnvironment;

namespace
{

/// What a run of the command left behind.
struct Outcome
{
    int status = 0;  ///< Its exit status.
    std::string out; ///< Its standard output.
    std::string err; ///< Its standard error stream.
};

/// Runs the command.
[[nodiscard]] Outcome run(core::platform::FileSystem const& files,
                          std::vector<char const*> const& args,
                          CheckSettings const& settings = {})
{
    auto out = std::ostringstream {};
    auto err = std::ostringstream {};
    auto const status = runCheckCommand(args, files, out, err, settings);
    return { .status = status, .out = out.str(), .err = err.str() };
}

/// Two signed divisions, each of which can overflow and divide by zero, a clause and a resource.
constexpr auto Correct = "let ratio (a: i64) (b: i64): i64\n"
                         "    requires b > 0\n"
                         "    =\n"
                         "    let c = a / b\n"
                         "    b / c\n"
                         "let keep (h: FileHandle) =\n"
                         "    let manual file = h\n"
                         "    file\n";

/// A correct program without a tree, and with one clause.
constexpr auto NotSupported = "let p = tryPort 1\ntype Port = i64 where self > 0\nprintln p\n";

constexpr auto WithTypeError = "let x: i64 = \"a\"\nprintln x\n";
constexpr auto TypeErrorPlace = std::string_view { ":1:14\n  | let x: i64 = \"a\"\n                 ^^^\n" };

/// The line of the summary for one file with an error that hides only what needs the types.
constexpr auto TypesUnknown = std::string_view {
    "not counted because of errors in 1 file: places to prove, kinds not supported yet\n"
};
/// The line for one file with an error that hides everything.
constexpr auto AllUnknown =
    std::string_view { "not counted because of errors in 1 file: places to prove, kinds not "
                       "supported yet, clauses, manual resources\n" };

/// @param lines All but the last line of a summary.
/// @return The summary with the line that each one ends with.
[[nodiscard]] std::string complete(std::string_view lines)
{
    return std::format("{}not checked yet in any file: effects (uses), whether loops and recursion end\n",
                       lines);
}

/// Takes no text, like a full disk.
class FullBuffer: public std::streambuf
{
};

/// Takes all text and fails when it is passed on, like the buffer of a file on a full disk.
class LateBuffer: public std::stringbuf
{
  protected:
    int sync() override { return -1; }
};

/// @return How often a text is in another one.
[[nodiscard]] std::size_t countOf(std::string_view text, std::string_view part)
{
    return static_cast<std::size_t>(std::ranges::distance(text | std::views::split(part))) - 1;
}

/// @return The value of `file` of each entry.
[[nodiscard]] std::vector<std::string> namesOf(nlohmann::json const& entries)
{
    auto names = std::vector<std::string> {};
    for (auto const& entry: entries)
        names.push_back(entry.at("file").get<std::string>());
    return names;
}

} // namespace

TEST_CASE("CheckCommand: the summary of a correct file")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", Correct);
    auto const outcome = run(files, { "/p/a.endo" });
    CHECK(outcome.err.empty());
    CHECK(outcome.out
          == complete("ok: 1 file, no errors\n"
                      "not verified: 4 places still need a proof\n"
                      "not checked yet: 1 clause\n"
                      "manual resources: 1\n"));
    CHECK(outcome.status == 0);
}

TEST_CASE("CheckCommand: lines about nothing are left out")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "println \"a\"\n");
    auto const outcome = run(files, { "/p/a.endo" });
    CHECK(outcome.out == complete("ok: 1 file, no errors\n"));
    CHECK(outcome.status == 0);
}

TEST_CASE("CheckCommand: effects that a file does not declare are no silent 'ok'")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "let f (x: i64): i64 =\n    println \"side effect\"\n    x\nprintln (f 1)\n");
    CHECK(run(files, { "/p/a.endo" }).out == complete("ok: 1 file, no errors\n"));
    CHECK(nlohmann::json::parse(run(files, { "/p/a.endo", "--json" }).out).at("notCheckedInAnyFile")
          == nlohmann::json { "effects (uses)", "whether loops and recursion end" });
}

TEST_CASE("CheckCommand: a type error")
{
    auto files = InMemoryFileSystem {};
    files.setCurrentPath("/p");
    files.addFile("/p/sub/a.endo", WithTypeError);
    auto const outcome = run(files, { "sub/a.endo" });
    CHECK(outcome.err.starts_with("error: "));
    CHECK(outcome.err.contains("\n  --> sub/a.endo" + std::string { TypeErrorPlace }));
    CHECK(outcome.out == complete(std::format("failed: 1 file, 1 error\n{}", TypesUnknown)));
    CHECK(outcome.status == 1);
}

TEST_CASE("CheckCommand: errors come in the order of their places")
{
    // The unknown name is found before any type is looked at.
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "let x: i64 = \"a\"\nimport Nowhere\nlet y = nope + 1\nprintln x\n");
    auto const outcome = run(files, { "/p/a.endo", "--json" });
    auto const parsed = nlohmann::json::parse(outcome.out);
    auto const& report = parsed.at("files").at(0);
    auto places = std::vector<std::pair<int, std::string>> {};
    for (auto const& diagnostic: report.at("diagnostics"))
        places.emplace_back(diagnostic.at("line").get<int>(), diagnostic.at("severity").get<std::string>());
    CHECK(places
          == std::vector<std::pair<int, std::string>> {
              { 1, "error" }, { 2, "error" }, { 2, "note" }, { 3, "error" } });
}

TEST_CASE("CheckCommand: a circular import is reported once")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/A.endo", "import B\nlet a: i64 = 1\n");
    files.addFile("/p/B.endo", "import A\nlet b: i64 = 1\n");
    auto const outcome = run(files, { "/p" });
    CHECK(outcome.status == 1);
    CHECK(countOf(outcome.err, "  --> /p/A.endo:1:8\n") == 1);
    CHECK(countOf(outcome.err, "  --> /p/B.endo:1:8\n") == 1);
    CHECK(countOf(outcome.err, "error: ") == 2);
    CHECK(outcome.out.starts_with("failed: 2 files, 2 errors\n"));
}

TEST_CASE("CheckCommand: a warning is no error")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo",
                  "let f (n: i64): str =\n"
                  "    match n with\n"
                  "    | _ -> \"a\"\n"
                  "    | 1 -> \"b\"\n"
                  "println (f 1)\n");
    auto const outcome = run(files, { "/p/a.endo" });
    CHECK(outcome.err.starts_with("warning: this pattern is never reached\n"));
    CHECK(outcome.out == complete("ok: 1 file, no errors, 1 warning\n"));
    CHECK(outcome.status == 0);
}

TEST_CASE("CheckCommand: a name that nothing uses")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "let x = 42\n");
    auto const outcome = run(files, { "/p/a.endo" });
    CHECK(outcome.err
          == "warning: 'x' is never used\n"
             "  --> /p/a.endo:1:5\n"
             "  | let x = 42\n"
             "        ^\n"
             "  fix: remove it, or let its name begin with '_'\n");
    CHECK(outcome.out == complete("ok: 1 file, no errors, 1 warning\n"));
    CHECK(outcome.status == 0);

    auto const json = run(files, { "/p/a.endo", "--json" });
    CHECK(json.err.empty());
    CHECK(json.status == 0);
    auto const report = nlohmann::json::parse(json.out);
    auto const& diagnostics = report.at("files").at(0).at("diagnostics");
    REQUIRE(diagnostics.size() == 1);
    CHECK(diagnostics.at(0).at("severity") == "warning");
    CHECK(diagnostics.at(0).at("message") == "'x' is never used");
    CHECK(diagnostics.at(0).at("line") == 1);
    CHECK(diagnostics.at(0).at("column") == 5);
}

TEST_CASE("CheckCommand: what is not supported yet has a line of its own")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo",
                  "let f (a: i64) (b: i64): i64 = a / b\nprintln (f 6 2)\n"
                  "let p = tryPort 1\ntype Port = i64 where self > 0\nprintln p\n");
    auto const outcome = run(files, { "/p/a.endo" });
    CHECK(outcome.err.empty());
    CHECK(
        outcome.out
        == complete("ok: 1 file, no errors\n"
                    "not verified: number unknown, 1 file has no tree yet\n"
                    "not supported yet: 'try' in front of the name of a type; there may be more inside them\n"
                    "not checked yet: 1 clause\n"));
    CHECK(outcome.status == 0);

    // The places that need a proof are known only for a file that has a tree.
    files.addFile("/p/b.endo", Correct);
    CHECK(
        run(files, { "/p" }).out
        == complete("ok: 2 files, no errors\n"
                    "not verified: at least 4 places still need a proof, 1 file has no tree yet\n"
                    "not supported yet: 'try' in front of the name of a type; there may be more inside them\n"
                    "not checked yet: 2 clauses\n"
                    "manual resources: 1\n"));
}

TEST_CASE("CheckCommand: a command is nothing that is left to check")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "& git status\nprintln \"a\"\n");
    auto const outcome = run(files, { "/p/a.endo" });
    CHECK(outcome.err.empty());
    CHECK(outcome.out == complete("ok: 1 file, no errors\n"));
    CHECK(outcome.status == 0);
}

TEST_CASE("CheckCommand: what is not supported yet is named, not counted")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo",
                  "let p = tryPort 1\nlet q = tryPort 2\ntype Port = i64 where self > 0\n"
                  "let opened (): FileHandle = unreachable\nlet use (a as b) = opened ()\n");
    CHECK(run(files, { "/p" })
              .out.contains("\nnot supported yet: 'let use' that takes a value apart at the top level, 'try' "
                            "in front of the name of a type; there may be more inside them\n"));
    files.addFile("/p/b.endo", NotSupported);
    CHECK(run(files, { "/p" })
              .out.contains("\nnot supported yet: 'let use' that takes a value apart at the top level, 'try' "
                            "in front of the name of a type (2 files); there may be more inside them\n"));
    files.addFile("/p/c.endo", WithTypeError);
    CHECK(run(files, { "/p" })
              .out.contains("\nnot supported yet: 'let use' that takes a value apart at the top level, 'try' "
                            "in front of the name of a type (2 files); there may be more inside them, "
                            "errors in 1 file\n"));
}

TEST_CASE("CheckCommand: text that cannot be parsed can hide clauses")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo",
                  GENERATE("let bad (n: i64\n    requires n > 0\n    =\n    n\n",
                           "// \xFF\nlet good (n: i64): i64\n    requires n > 0\n    =\n    n\n"));
    auto const outcome = run(files, { "/p/a.endo" });
    CHECK(outcome.status == 1);
    CHECK(outcome.out == complete(std::format("failed: 1 file, 1 error\n{}", AllUnknown)));

    auto const parsed = nlohmann::json::parse(run(files, { "/p/a.endo", "--json" }).out);
    for (auto const* const key: { "dutiesKnown", "kindsNotSupportedKnown", "notCheckedKnown", "manualKnown" })
        CHECK(parsed.at("files").at(0).at(key) == false);

    // What can be parsed in another file is counted.
    files.addFile("/p/b.endo", Correct);
    CHECK(run(files, { "/p" }).out
          == complete("failed: 2 files, 1 error\n"
                      "not verified: at least 4 places still need a proof, errors in 1 file\n"
                      "not supported yet: unknown, errors in 1 file\n"
                      "not checked yet: at least 1 clause, errors in 1 file\n"
                      "manual resources: at least 1, errors in 1 file\n"));

    // Only what has the same reason shares a line.
    files.addFile("/p/b.endo", WithTypeError);
    CHECK(run(files, { "/p" }).out
          == complete("failed: 2 files, 2 errors\n"
                      "not counted because of errors in 2 files: places to prove, kinds not supported yet\n"
                      "not counted because of errors in 1 file: clauses, manual resources\n"));
    files.addFile("/p/b.endo", NotSupported);
    CHECK(
        run(files, { "/p" }).out
        == complete(
            "failed: 2 files, 1 error\n"
            "not verified: number unknown, errors in 1 file, 1 file has no tree yet\n"
            "not supported yet: 'try' in front of the name of a type; there may be more inside them, errors "
            "in 1 file\n"
            "not checked yet: at least 1 clause, errors in 1 file\n"
            "manual resources: number unknown, errors in 1 file\n"));
}

TEST_CASE("CheckCommand: output that cannot be written")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", Correct);
    files.addFile("/p/b.endo", WithTypeError);
    auto const args = GENERATE(std::vector { "/p/a.endo" },
                               std::vector { "/p/b.endo" },
                               std::vector { "/p/a.endo", "--json" },
                               std::vector { "/p/a.endo", "--tree" },
                               std::vector { "--help" });
    auto buffer = FullBuffer {};
    auto out = std::ostream { &buffer };
    auto err = std::ostringstream {};
    CHECK(runCheckCommand(args, files, out, err) == 2);
    CHECK(err.str().ends_with("endo check: cannot write the output\n"));

    auto lateBuffer = LateBuffer {};
    auto lateOut = std::ostream { &lateBuffer };
    auto lateErr = std::ostringstream {};
    CHECK(runCheckCommand(args, files, lateOut, lateErr) == 2);
    CHECK(lateErr.str().ends_with("endo check: cannot write the output\n"));
}

TEST_CASE("CheckCommand: an imported module that is not there or cannot be read")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/q/b.endo", "import Nowhere\nimport Gone\nprintln \"b\"\n");
    files.addFile("/p/a.endo", "import Util\nprintln \"a\"\n");
    files.addFile("/p/Util.endo", "let a: i64 = 1\n");
    files.denyAccess("/p/Util.endo");
    auto const outcome = run(files, { "/p/a.endo" });
    CHECK(outcome.err.contains("  --> /p/a.endo:1:8\n"));
    CHECK(outcome.status == 1);
    CHECK(run(files, { "/p/Util.endo" }).status == 2);

    // Nobody knows what is in the modules.
    CHECK(outcome.out == complete(std::format("failed: 1 file, 1 error\n{}", AllUnknown)));
    CHECK(run(files, { "/p/a.endo", "/q" })
              .out.contains(
                  "\nnot counted because of errors in 2 files: places to prove, kinds not supported yet, "
                  "clauses, manual resources\n"));
    CHECK(nlohmann::json::parse(run(files, { "/q", "--json" }).out).at("modulesKnown") == false);

    // It is counted by the file that imports it, which need not be one that was asked for.
    files.addFile("/r/c.endo", "import Middle\nprintln \"c\"\n");
    files.addFile("/r/Middle.endo", "import Nowhere\nlet a: i64 = 1\n");
    CHECK(run(files, { "/r/c.endo" }).out.ends_with(complete(AllUnknown)));
}

TEST_CASE("CheckCommand: files that cannot be read")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", WithTypeError);
    files.addDirectory("/empty");
    auto const* const path = GENERATE("/p/missing.endo", "/empty");
    auto const outcome = run(files, { "/p/a.endo", path });
    CHECK(outcome.err.starts_with("error: "));
    CHECK(outcome.err.ends_with("\n  --> " + std::string { path } + "\n"));
    CHECK(countOf(outcome.err, "error: ") == 1);
    CHECK(outcome.out.empty());
    CHECK(outcome.status == 2);
}

TEST_CASE("CheckCommand: wrong usage")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", Correct);
    files.addFile("/p/b.endo", Correct);
    auto const [args, message] = GENERATE(table<std::vector<char const*>, std::string>({
        { {}, "no file or folder is given" },
        { { "--json" }, "no file or folder is given" },
        { { "/p/a.endo", "--fresh" }, "unknown option '--fresh'" },
        { { "/p/a.endo", "--forbid=assume" }, "unknown option '--forbid=assume'" },
        { { "/p/a.endo", "--signatures" }, "unknown option '--signatures'" },
        { { "/p/a.endo", "--json=x" }, "unknown option '--json=x'" },
        { { "/p/a.endo", "--module-path" }, "'--module-path' needs a value" },
        { { "/p/a.endo", "--module-path=" }, "'--module-path' needs a value" },
        { { "--module-path", "--json", "/p/a.endo" },
          "'--module-path' needs a value, but '--json' looks like an option" },
        { { "--module-path=--json", "/p/a.endo" },
          "'--module-path' needs a value, but '--json' looks like an option" },
        { { "/p/a.endo", "--tree", "--json" }, "'--json' and '--tree' exclude each other" },
        { { "/p/a.endo", "/p/b.endo", "--tree" }, "'--tree' needs exactly one file" },
        { { "/p", "--tree" }, "'--tree' needs exactly one file" },
    }));
    auto const outcome = run(files, args);
    CHECK(outcome.err == "endo check: " + message + "\nTry 'endo check --help' for more information.\n");
    CHECK(outcome.out.empty());
    CHECK(outcome.status == 2);
}

TEST_CASE("CheckCommand: help")
{
    auto const outcome = run(InMemoryFileSystem {}, { GENERATE("--help", "-h") });
    CHECK(outcome.out.starts_with("Usage: endo check [OPTIONS] FILE...\n"));
    for (auto const* const option: { "--module-path=DIR",
                                     "--json",
                                     "--tree",
                                     "-h, --help",
                                     "2 for wrong usage, for a FILE that cannot be read",
                                     "endo ./check" })
        CHECK(outcome.out.contains(option));
    CHECK(outcome.err.empty());
    CHECK(outcome.status == 0);
}

TEST_CASE("CheckCommand: a folder")
{
    auto files = InMemoryFileSystem {};
    files.setCurrentPath("/p");
    for (auto const* const path: { "/p/b.endo",
                                   "/p/a/z.endo",
                                   "/p/a.endo",
                                   "/p/c.txt",
                                   "/p/.git/x.endo",
                                   "/p/a/build/x.endo",
                                   "/p/node_modules/x.endo",
                                   "/p/.local-env.endo" })
        files.addFile(path, "println \"a\"\n");

    auto const outcome = run(files, { ".", "--json" });
    CHECK(namesOf(nlohmann::json::parse(outcome.out).at("files"))
          == std::vector<std::string> { "./.local-env.endo", "./a/z.endo", "./a.endo", "./b.endo" });

    // A folder that is given is searched, whatever its name is.
    CHECK(run(files, { ".git" }).out == complete("ok: 1 file, no errors\n"));
}

TEST_CASE("CheckCommand: links in a folder")
{
    auto const& files = core::platform::NativeFileSystem::instance();
    auto const root = core::testing::ScopedTempDir { "endo_check_links" };
    auto const project = root.path() / "project";
    REQUIRE(files.createDirectories(project).has_value());
    REQUIRE(files.createDirectories(root.path() / "other").has_value());
    for (auto const* const path: { "project/a.endo", "other/linked.endo", "other/x.endo" })
        REQUIRE(files.writeFile(root.path() / path, "println \"a\"\n").has_value());

    auto error = std::error_code {};
    std::filesystem::create_symlink(root.path() / "other" / "linked.endo", project / "link.endo", error);
    if (error)
        SKIP("this system does not let the user make links");
    std::filesystem::create_symlink(root.path() / "nowhere.endo", project / "broken.endo", error);
    std::filesystem::create_directory_symlink(root.path() / "other", project / "folder", error);
    std::filesystem::create_directory_symlink(project, project / "loop", error);
    REQUIRE(!error);

    auto const folder = project.string();
    auto const outcome = run(files, { folder.c_str(), "--json" });
    CHECK(outcome.status == 0);
    CHECK(namesOf(nlohmann::json::parse(outcome.out).at("files"))
          == std::vector { (project / "a.endo").generic_string(), (project / "link.endo").generic_string() });
}

TEST_CASE("CheckCommand: a script and a link to it that is a module")
{
    auto const& files = core::platform::NativeFileSystem::instance();
    auto const root = core::testing::ScopedTempDir { "endo_check_roles" };
    auto const script = (root.path() / "a.endo").generic_string();
    auto const module = (root.path() / "Alias.endo").generic_string();
    // As a module, the file has an entry for its last line and an error for the missing type.
    auto const* const source =
        GENERATE("println \"a\"\n", "let half x = x / 2.0\nlet y = half 4.0\nprintln y\n");
    REQUIRE(files.writeFile(script, source).has_value());
    auto error = std::error_code {};
    std::filesystem::create_symlink(script, module, error);
    if (error)
        SKIP("this system does not let the user make links");

    auto const forwards = run(files, { script.c_str(), module.c_str() });
    auto const backwards = run(files, { module.c_str(), script.c_str() });
    CHECK(forwards.out.contains("not checked yet: 1 clause\n"));
    CHECK(forwards.out == backwards.out);
    CHECK(forwards.status == backwards.status);

    // Only the name differs: it is the first one that was given.
    auto const withoutNames = [&](std::vector<char const*> const& args) {
        auto report = nlohmann::json::parse(run(files, args).out).at("files");
        REQUIRE(report.size() == 1);
        report.at(0).erase("file");
        for (auto& diagnostic: report.at(0).at("diagnostics"))
            diagnostic.erase("file");
        return report;
    };
    CHECK(withoutNames({ "--json", script.c_str(), module.c_str() })
          == withoutNames({ "--json", module.c_str(), script.c_str() }));
}

TEST_CASE("CheckCommand: a module that several files import counts once")
{
    auto files = InMemoryFileSystem {};
    files.setCurrentPath("/p");
    files.addFile("/p/a.endo", "import Util\nprintln (Util.half 4)\n");
    files.addFile("/p/b.endo", "import Util\nprintln (Util.half 6)\n");
    files.addFile("/p/Util.endo", "let half (n: i64): i64 = n / 2\n");
    auto const once = run(files, { "Util.endo" });
    auto const all = run(files, { "a.endo", "b.endo", "Util.endo" });
    CHECK(all.out == "ok: 3 files, no errors\n" + once.out.substr(once.out.find('\n') + 1));
    CHECK(all.out.contains("not verified: "));

    // Its errors are printed once too, with the path that was given.
    files.addFile("/p/Util.endo", "let half (n: i64): i64 = \"a\"\n");
    auto const faulty = run(files, { "a.endo", "b.endo", "Util.endo", "Util.endo" });
    CHECK(faulty.out
          == complete("failed: 3 files, 1 error\n"
                      "not counted because of errors in 1 file: places to prove, kinds not supported yet\n"));
    CHECK(countOf(faulty.err, "  --> ") == 1);
    CHECK(faulty.err.contains("  --> Util.endo:1:26\n"));
    CHECK(faulty.status == 1);
}

TEST_CASE("CheckCommand: a module from outside")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "import Util\nprintln (Util.half 4)\n");
    files.addFile("/lib/Util.endo", "let half (n: i64): i64 = \"a\"\n");
    auto const args = GENERATE(std::vector { "/p", "--module-path=/lib" },
                               std::vector { "--module-path", "/lib", "/p/a.endo" });
    auto const outcome = run(files, args);
    CHECK(outcome.err.contains("  --> /lib/Util.endo:1:26\n"));
    CHECK(outcome.out.starts_with("failed: 1 file, 1 error\n"));
    CHECK(outcome.status == 1);

    auto json = args;
    json.push_back("--json");
    auto const report = nlohmann::json::parse(run(files, json).out);
    CHECK(namesOf(report.at("files")) == std::vector<std::string> { "/p/a.endo" });
    CHECK(namesOf(report.at("modules")) == std::vector<std::string> { "/lib/Util.endo" });
}

TEST_CASE("CheckCommand: the order of the folders with modules")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "import Util\nprintln Util.name\n");
    auto const* const faulty = "let name: str = 1\n";
    auto const settings = CheckSettings { .modulePaths = { "/user" } };
    for (auto const* const folder: { "/user", "/lib", "/p" })
    {
        files.addFile(std::filesystem::path { folder } / "Util.endo", faulty);
        auto const outcome = run(files, { "/p/a.endo", "--module-path=/lib" }, settings);
        CHECK(outcome.err.contains("  --> " + std::string { folder } + "/Util.endo:1:17\n"));
        CHECK(countOf(outcome.err, "  --> ") == 1);
    }
}

TEST_CASE("CheckCommand: JSON")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", Correct);
    files.addFile("/p/b.endo", WithTypeError);
    files.addFile("/p/c.endo", NotSupported);
    auto const outcome = run(files, { "--json", "/p" });
    CHECK(outcome.err.empty());
    CHECK(outcome.status == 1);

    auto const report = nlohmann::json::parse(outcome.out);
    CHECK(report.at("modules").empty());
    auto const& reports = report.at("files");
    REQUIRE(reports.size() == 3);

    auto const& correct = reports.at(0);
    CHECK(correct.at("diagnostics").empty());
    CHECK(correct.at("duties").size() == 4);
    CHECK(correct.at("dutiesKnown") == true);
    CHECK(correct.at("manual").size() == 1);
    CHECK(correct.at("kindsNotSupported").empty());
    CHECK(correct.at("kindsNotSupportedKnown") == true);
    CHECK(report.at("modulesKnown") == true);
    REQUIRE(correct.at("notChecked").size() == 1);
    CHECK(correct.at("notChecked").at(0).at("what") == "requires");
    CHECK(correct.at("notChecked").at(0).at("line") == 2);

    auto const& faulty = reports.at(1);
    CHECK(faulty.at("dutiesKnown") == false);
    CHECK(faulty.at("kindsNotSupportedKnown") == false);
    CHECK(faulty.at("notCheckedKnown") == true);
    CHECK(faulty.at("manualKnown") == true);
    REQUIRE(faulty.at("diagnostics").size() == 1);
    auto const& diagnostic = faulty.at("diagnostics").at(0);
    CHECK(diagnostic.at("severity") == "error");
    CHECK(diagnostic.at("message").is_string());
    CHECK(diagnostic.at("hint").is_string());
    CHECK(diagnostic.at("file") == "/p/b.endo");
    CHECK(diagnostic.at("line") == 1);
    CHECK(diagnostic.at("column") == 14);
    CHECK(diagnostic.at("endLine") == 1);
    CHECK(diagnostic.at("endColumn") == 17);

    auto const& command = reports.at(2);
    REQUIRE(command.at("kindsNotSupported").size() == 1);
    CHECK(command.at("kindsNotSupported").at(0).at("kind") == "'try' in front of the name of a type");
    CHECK(command.at("kindsNotSupported").at(0).at("firstPlace").at("line") == 1);
    // Something else that is not supported can be inside of it.
    CHECK(command.at("kindsNotSupportedKnown") == false);
    CHECK(command.at("notChecked").size() == 1);
}

TEST_CASE("CheckCommand: JSON of a file that is no UTF-8")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a\xFF.endo", "println \"\xFF\"\n");
    auto const outcome = run(files, { "--json", "/p/a\xFF.endo" });
    auto const report = nlohmann::json::parse(outcome.out);
    CHECK(report.at("files").at(0).at("diagnostics").size() == 1);
    CHECK(outcome.status == 1);
}

TEST_CASE("CheckCommand: the tree")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", Correct);
    auto const outcome = run(files, { "/p/a.endo", "--tree" });
    CHECK(outcome.err.empty());
    CHECK(outcome.out.starts_with("("));
    CHECK(outcome.out.ends_with(")\n"));
    CHECK(outcome.out.contains("\"ratio\""));
    CHECK(!outcome.out.contains("not verified"));
    CHECK(outcome.status == 0);

    files.addFile("/p/b.endo", WithTypeError);
    auto const faulty = run(files, { "/p/b.endo", "--tree" });
    CHECK(faulty.err.contains("  --> /p/b.endo:1:14\n"));
    CHECK(faulty.out.empty());
    CHECK(faulty.status == 1);

    // Who asked for a tree and gets none is told so by the status too.
    files.addFile("/p/c.endo", NotSupported);
    auto const command = run(files, { "/p/c.endo", "--tree" });
    CHECK(command.err.starts_with("error: there is no tree, not supported yet: 'try' in front of the name of "
                                  "a type\n  --> /p/c.endo:1:"));
    CHECK(command.out.empty());
    CHECK(command.status == 1);
}

TEST_CASE("CheckCommand: colors")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", WithTypeError);
    auto const plain = run(files, { "/p/a.endo" });
    CHECK(!plain.err.contains('\033'));
    auto const colored =
        run(files, { "/p/a.endo" }, { .modulePaths = {}, .errorStyle = ErrorStyle::Colored });
    CHECK(colored.err.starts_with("\033["));
    CHECK(!colored.out.contains('\033'));

    // The text is the same.
    auto text = std::string {};
    auto isInSequence = false;
    for (auto const character: colored.err)
    {
        isInSequence = isInSequence || character == '\033';
        if (!isInSequence)
            text += character;
        isInSequence = isInSequence && character != 'm';
    }
    CHECK(text == plain.err);
}

TEST_CASE("CheckCommand: settings")
{
    auto const [noColor, target, style] = GENERATE(table<std::string, ErrorTarget, ErrorStyle>({
        { "", ErrorTarget::Terminal, ErrorStyle::Colored },
        { "1", ErrorTarget::Terminal, ErrorStyle::Plain },
        { "", ErrorTarget::Other, ErrorStyle::Plain },
        { "1", ErrorTarget::Other, ErrorStyle::Plain },
    }));
    auto const settings =
        checkSettingsFor(FakeEnvironment { { { "HOME", "/home/u" }, { "NO_COLOR", noColor } } }, target);
    CHECK(settings.errorStyle == style);
    CHECK(settings.modulePaths
          == std::vector<std::filesystem::path> { "/home/u/.config/endo/modules",
                                                  endo::shippedModuleFolder() });

    auto const bare = checkSettingsFor(FakeEnvironment {}, target);
    CHECK(bare.modulePaths == std::vector { endo::shippedModuleFolder() });
    CHECK((bare.errorStyle == ErrorStyle::Colored) == (target == ErrorTarget::Terminal));
}

TEST_CASE("ModuleFolders: which, and in which order")
{
    using Folders = std::vector<std::filesystem::path>;
    auto const home = FakeEnvironment { { { "HOME", "/home/u" } } };
    CHECK(endo::moduleFolders({ "/first", "second" }, home, "/share/modules")
          == Folders { "/first", "second", "/home/u/.config/endo/modules", "/share/modules" });
    CHECK(endo::moduleFolders(
              {}, FakeEnvironment { { { "HOME", "/home/u" }, { "XDG_CONFIG_HOME", "/config" } } }, "")
          == Folders { "/config/endo/modules" });

    // Never one below the working directory by accident.
    CHECK(endo::moduleFolders({}, FakeEnvironment { { { "HOME", "" } } }, "/share/modules")
          == Folders { "/share/modules" });
    CHECK(endo::moduleFolders({}, FakeEnvironment {}, "").empty());
}
