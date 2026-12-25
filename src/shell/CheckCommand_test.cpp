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
#include <catch2/matchers/catch_matchers_container_properties.hpp>

#include <algorithm>
#include <chrono>
#include <expected>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <memory>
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

#include <frontend/check/AliasingFileSystem_testing.hpp>
#include <frontend/check/Signatures.hpp>
#include <nlohmann/json.hpp>
#include <verifier/Solver.hpp>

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

/// The settings of a run that does not check effects, for what is said about everything else.
[[nodiscard]] CheckSettings withoutEffects()
{
    return {
        .modulePaths = {}, .errorStyle = {}, .effects = endo::frontend::EffectChecks::Off, .namesOf = {}
    };
}

/// Runs the command.
[[nodiscard]] Outcome run(core::platform::FileSystem const& files,
                          std::vector<char const*> const& args,
                          CheckSettings const& settings = withoutEffects())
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
constexpr auto NotSupported =
    "let p: option<Port<5>> = tryPort 1\ntype Port<'n: i64> = i64 where self > 'n\nprintln p\n";

constexpr auto WithTypeError = "let x: i64 = \"a\"\nprintln x\n";
constexpr auto TypeErrorPlace = std::string_view { ":1:14\n  | let x: i64 = \"a\"\n                 ^^^\n" };

/// The line of the summary for one file with an error that hides only what needs the types.
constexpr auto TypesUnknown = std::string_view {
    "not counted because of errors in 1 file: places to prove, kinds not supported yet\n"
};
/// The line for one file with an error that hides everything.
constexpr auto AllUnknown =
    std::string_view { "not counted because of errors in 1 file: places to prove, kinds not "
                       "supported yet, what waits for a proof, manual resources\n" };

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

/// @return What a file has.
[[nodiscard]] std::string textOf(core::platform::FileSystem const& files, std::filesystem::path const& path)
{
    return files.readFile(path).value_or("<cannot be read>");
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
                      "not verified: 5 places still need a proof\n"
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

TEST_CASE("CheckCommand: effects are checked unless somebody asks for something else")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "println 1\n");
    auto const wrong = run(files, { "/p/a.endo" }, CheckSettings {});
    CHECK(wrong.err.starts_with("error: this script uses console, since it calls 'println' in line 1\n"));
    CHECK(wrong.out.starts_with("failed: 1 file, 1 error\n"));
    CHECK(wrong.status == 1);

    files.addFile("/p/a.endo", "uses console\nprintln 1\n");
    auto const correct = run(files, { "/p/a.endo" }, CheckSettings {});
    CHECK_THAT(correct.err, Catch::Matchers::IsEmpty());
    CHECK(correct.out == "ok: 1 file, no errors\n");
    CHECK(correct.status == 0);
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
    files.addFile(
        "/p/a.endo",
        "let f (a: i64) (b: i64): i64 = a / b\nprintln (f 6 2)\n"
        "let p: option<Port<5>> = tryPort 1\ntype Port<'n: i64> = i64 where self > 'n\nprintln p\n");
    auto const outcome = run(files, { "/p/a.endo" });
    CHECK(outcome.err.empty());
    CHECK(
        outcome.out
        == complete("ok: 1 file, no errors\n"
                    "not verified: number unknown, 1 file has no tree yet\n"
                    "not supported yet: 'try' in front of the name of a type; there may be more inside them\n"
                    "waiting for a proof: 1 clause\n"));
    CHECK(outcome.status == 0);

    // The places that need a proof are known only for a file that has a tree.
    files.addFile("/p/b.endo", Correct);
    CHECK(
        run(files, { "/p" }).out
        == complete("ok: 2 files, no errors\n"
                    "not verified: at least 5 places still need a proof, 1 file has no tree yet\n"
                    "not supported yet: 'try' in front of the name of a type; there may be more inside them\n"
                    "waiting for a proof: 1 clause\n"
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
                  "let p: option<Port<5>> = tryPort 1\ntype Port<'n: i64> = i64 where self > 'n\n"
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
    for (auto const* const key: { "dutiesKnown", "kindsNotSupportedKnown", "waitingKnown", "manualKnown" })
        CHECK(parsed.at("files").at(0).at(key) == false);

    // What can be parsed in another file is counted.
    files.addFile("/p/b.endo", Correct);
    CHECK(run(files, { "/p" }).out
          == complete(
              "failed: 2 files, 1 error\n"
              "not verified: at least 5 places still need a proof, errors in 1 file\n"
              "not counted because of errors in 1 file: kinds not supported yet, what waits for a proof\n"
              "manual resources: at least 1, errors in 1 file\n"));

    // Only what has the same reason shares a line.
    files.addFile("/p/b.endo", WithTypeError);
    CHECK(run(files, { "/p" }).out
          == complete("failed: 2 files, 2 errors\n"
                      "not counted because of errors in 2 files: places to prove, kinds not supported yet\n"
                      "not counted because of errors in 1 file: what waits for a proof, manual resources\n"));
    files.addFile("/p/b.endo", NotSupported);
    CHECK(
        run(files, { "/p" }).out
        == complete(
            "failed: 2 files, 1 error\n"
            "not verified: number unknown, errors in 1 file, 1 file has no tree yet\n"
            "not supported yet: 'try' in front of the name of a type; there may be more inside them, errors "
            "in 1 file\n"
            "waiting for a proof: at least 1 clause, errors in 1 file\n"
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
                  "what waits for a proof, manual resources\n"));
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
        { { "/p/a.endo", "--signatures" }, "'a' is a script, and has no signatures" },
        { { "/p/A.endo", "/p/init.endo", "--signatures" },
          "'init' is a session file, and has no signatures" },
        { { "/p/A.endo", "--signatures", "--json" }, "'--signatures' and '--json' exclude each other" },
        { { "/p/A.endo", "--signatures", "--tree" }, "'--signatures' and '--tree' exclude each other" },
        { { "/p/a.endo", "--json=x" }, "unknown option '--json=x'" },
        { { "/p/a.endo", "--module-path" }, "'--module-path' needs a value" },
        { { "/p/a.endo", "--module-path=" }, "'--module-path' needs a value" },
        { { "--module-path", "--json", "/p/a.endo" },
          "'--module-path' needs a value, but '--json' looks like an option" },
        { { "--module-path=--json", "/p/a.endo" },
          "'--module-path' needs a value, but '--json' looks like an option" },
        { { "/p/a.endo", "--fix", "--json" }, "'--fix' and '--json' exclude each other" },
        { { "/p/a.endo", "--tree", "--fix" }, "'--fix' and '--tree' exclude each other" },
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
                                     "--fix",
                                     "--signatures",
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
    std::filesystem::create_symlink(project / "a.endo", project / "inside.endo", error);
    std::filesystem::create_symlink(root.path() / "nowhere.endo", project / "broken.endo", error);
    std::filesystem::create_directory_symlink(root.path() / "other", project / "folder", error);
    std::filesystem::create_directory_symlink(project, project / "loop", error);
    REQUIRE(!error);

    auto const folder = project.string();
    auto const outcome = run(files, { folder.c_str(), "--json" });
    CHECK(outcome.status == 0);
    CHECK(namesOf(nlohmann::json::parse(outcome.out).at("files"))
          == std::vector { (project / "a.endo").generic_string() });
    // What is outside is named, once.
    CHECK(countOf(outcome.err, " leads out of the folder: name it to check it\n") == 2);
    CHECK(countOf(outcome.err, (project / "link.endo").generic_string() + " leads") == 1);
    CHECK(countOf(outcome.err, (project / "folder").generic_string() + " leads") == 1);

    // Nothing outside changes.
    auto const fixed = run(files, { "--fix", folder.c_str(), folder.c_str() });
    CHECK(countOf(fixed.err, "link.endo leads out of the folder: name it to correct it\n") == 1);
    CHECK(!fixed.out.contains("link.endo"));
    CHECK(textOf(files, root.path() / "other" / "linked.endo") == "println \"a\"\n");
    CHECK(textOf(files, project / "a.endo") == "uses console\n\nprintln \"a\"\n");

    // A link that is named is followed.
    auto const link = (project / "link.endo").generic_string();
    auto const named = run(files, { "--fix", link.c_str() });
    CHECK(named.out.starts_with(
        std::format("corrected: {} (a link to {})\n",
                    link,
                    files.weaklyCanonical(root.path() / "other" / "linked.endo").generic_string())));
    CHECK(textOf(files, root.path() / "other" / "linked.endo") == "uses console\n\nprintln \"a\"\n");
}

TEST_CASE("CheckCommand: a script and a link to it that is a module")
{
    auto const& files = core::platform::NativeFileSystem::instance();
    auto const root = core::testing::ScopedTempDir { "endo_check_roles" };
    auto const script = (root.path() / "a.endo").generic_string();
    auto const module = (root.path() / "Alias.endo").generic_string();
    // As a module, the second one has an error for the missing type.
    auto const* const source =
        GENERATE("println \"a\"\n", "let half x = x / 2.0\nlet y = half 4.0\nprintln y\n");
    REQUIRE(files.writeFile(script, source).has_value());
    auto error = std::error_code {};
    std::filesystem::create_symlink(script, module, error);
    if (error)
        SKIP("this system does not let the user make links");

    auto const forwards = run(files, { script.c_str(), module.c_str() });
    auto const backwards = run(files, { module.c_str(), script.c_str() });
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
    CHECK(correct.at("duties").size() == 5);
    CHECK(correct.at("dutiesKnown") == true);
    CHECK(correct.at("manual").size() == 1);
    CHECK(correct.at("kindsNotSupported").empty());
    CHECK(correct.at("kindsNotSupportedKnown") == true);
    CHECK(report.at("modulesKnown") == true);
    CHECK(correct.at("duties").at(0).at("kind") == "requires");
    CHECK(correct.at("duties").at(0).at("line") == 2);
    CHECK(correct.at("waiting").empty());

    auto const& faulty = reports.at(1);
    CHECK(faulty.at("dutiesKnown") == false);
    CHECK(faulty.at("kindsNotSupportedKnown") == false);
    // Nobody has looked for loops and recursions.
    CHECK(correct.at("waitingKnown") == false);
    CHECK(faulty.at("waitingKnown") == false);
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
    CHECK(command.at("waiting").size() == 1);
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

namespace
{

/// The settings of a run that checks effects.
[[nodiscard]] CheckSettings withEffects()
{
    return {
        .modulePaths = {}, .errorStyle = {}, .effects = endo::frontend::EffectChecks::On, .namesOf = {}
    };
}

/// A function that needs `uses console`, without and with it.
constexpr auto Say = std::string_view { "let say (s: str): unit = println s\n" };
constexpr auto SaidSay = std::string_view { "let say (s: str): unit\n    uses console = println s\n" };

/// A file system in which something else can happen to a file while it is replaced.
class DisturbedFiles final: public endo::frontend::testing::AliasingFileSystem
{
  public:
    explicit DisturbedFiles(std::initializer_list<core::platform::testing::FileEntry> files):
        AliasingFileSystem { files }
    {
    }

    Path unwritable;                  ///< Nothing can be put in the place of this file.
    mutable Path changesAfterReading; ///< This file gets another text once it was read.

    [[nodiscard]] Result<void> rename(Path const& from, Path const& to) const override
    {
        if (to == unwritable)
            return std::unexpected { std::string { "no space left on device" } };
        return AliasingFileSystem::rename(from, to);
    }

    [[nodiscard]] Result<std::string> readFile(Path const& path) const override
    {
        auto text = AliasingFileSystem::readFile(path);
        if (path == changesAfterReading)
        {
            changesAfterReading.clear();
            REQUIRE(writeFile(path, "println \"new\"\n").has_value());
        }
        return text;
    }

  private:
    [[nodiscard]] Path stored(Path const& path) const override { return path; }
};

} // namespace

TEST_CASE("CheckCommand: effects have one line for each question")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/average.endo",
                  "uses console\n\n"
                  "let average (xs: list<i64>): option<i64> =\n"
                  "    match xs with\n"
                  "    | [] -> None\n"
                  "    | _ ->\n"
                  "        match checkedSum xs with\n"
                  "        | Some total -> Some (total / length xs)\n"
                  "        | None -> None\n\n"
                  "println (average [10; 20; 60])\n");
    CHECK(run(files, { "/p/average.endo" }, withEffects()).out
          == "ok: 1 file, no errors\n"
             "not verified: 2 places still need a proof\n");

    files.addFile("/p/count.endo",
                  "uses console\n"
                  "let mut n = 3\n"
                  "\n"
                  "while n > 0 do\n"
                  "    n <- n - 1\n"
                  "let private half (n: i64): i64\n"
                  "    requires n > 0\n"
                  "  = n\n"
                  "let rec fib (n: i64): i64\n"
                  "    decreases n\n"
                  "  = if n < 2 then n else fib (n - 1) + fib (n - 2)\n"
                  "println (fib (half 9))\n");
    auto const outcome = run(files, { "/p/count.endo" }, withEffects());
    CHECK(outcome.err.empty());
    CHECK(outcome.out.ends_with("waiting for a proof: 2 loops or recursions\n"
                                "  /p/count.endo:4:1: whether this loop ends\n"
                                "  /p/count.endo:9:9: whether 'fib' ends\n"));
    auto const report = nlohmann::json::parse(run(files, { "/p/count.endo", "--json" }, withEffects()).out);
    CHECK(!report.contains("notCheckedInAnyFile"));
    auto const& file = report.at("files").at(0);
    CHECK(file.at("effects") == nlohmann::json { "console" });
    CHECK(file.at("effectsKnown") == true);
    CHECK(file.at("waitingKnown") == true);
    REQUIRE(file.at("waiting").size() == 2);
    CHECK(file.at("waiting").at(0).at("what") == "loop");
    CHECK(file.at("waiting").at(1).at("what") == "recursion");
    CHECK(file.at("waiting").at(1).at("name") == "fib");
}

TEST_CASE("CheckCommand: files that may do anything or never finish")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "uses process\n& git status\n");
    files.addFile("/p/b.endo", "uses process\n& git log\n");
    files.addFile("/p/c.endo", "uses diverge\nlet mut n = 1\nwhile true do\n    n <- 2\n");
    auto const outcome = run(files, { "/p" }, withEffects());
    CHECK(outcome.out.contains(
        "\nmay do anything: 2 files use process\nmay never finish: 1 file uses diverge\n"));
    auto const report = nlohmann::json::parse(run(files, { "/p", "--json" }, withEffects()).out);
    auto const& uses = report.at("files").at(0).at("unlimitedEffects");
    REQUIRE(uses.size() == 2);
    CHECK(uses.at(0).at("effect") == "process");
    CHECK(uses.at(0).at("declared") == true);
    CHECK(uses.at(0).at("line") == 1);
    CHECK(uses.at(1).at("declared") == false);
    CHECK(uses.at(1).at("line") == 2);

    // Without the checks, only what is written is known.
    auto const off = nlohmann::json::parse(run(files, { "/p", "--json" }).out).at("files");
    REQUIRE(off.at(0).at("unlimitedEffects").size() == 1);
    CHECK(off.at(0).at("unlimitedEffects").at(0).at("declared") == true);
    CHECK(off.at(2).at("unlimitedEffects").at(0).at("effect") == "diverge");
    CHECK(off.at(0).at("unlimitedEffectsKnown") == false);
    CHECK(off.at(2).at("waitingKnown") == false);
    CHECK(report.at("files").at(0).at("unlimitedEffectsKnown") == true);

    // There is only the line that says so.
    CHECK(run(files, { "/p/a.endo" }).out == complete("ok: 1 file, no errors\n"));
}

TEST_CASE("CheckCommand: effects that are not known are not none")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", WithTypeError);
    files.addFile("/p/b.endo", "ignore 1\n");
    auto const reports = nlohmann::json::parse(run(files, { "/p", "--json" }, withEffects()).out).at("files");
    CHECK(reports.at(0).at("effects").is_null());
    CHECK(reports.at(0).at("effectsKnown") == false);
    CHECK(reports.at(1).at("effects") == nlohmann::json::array());
    CHECK(reports.at(1).at("effectsKnown") == true);
    CHECK(run(files, { "/p/a.endo" }, withEffects())
              .out.contains(", what may do anything, what may never finish\n"));
    // The same if nobody has looked.
    auto const off = nlohmann::json::parse(run(files, { "/p/b.endo", "--json" }).out).at("files").at(0);
    CHECK(off.at("effects").is_null());
    CHECK(off.at("effectsKnown") == false);
}

TEST_CASE("CheckCommand: a file whose modules have errors has effects that nobody knows")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/main.endo", "import Tools\nTools.say \"a\"\n");
    files.addFile("/p/Tools.endo", "let say (s: str): unit = println s\nlet x: i64 = \"a\"\n");
    CHECK(run(files, { "/p" }, withEffects())
              .out.contains("\neffects not checked, since a module has errors: /p/main.endo\n"));
}

TEST_CASE("CheckCommand: JSON has the corrections")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "println 1\n");
    auto const report = nlohmann::json::parse(run(files, { "/p/a.endo", "--json" }, withEffects()).out);
    auto const& fix = report.at("files").at(0).at("diagnostics").at(0).at("fix");
    REQUIRE(fix.size() == 1);
    CHECK(fix.at(0).at("text") == "uses console\n\n");
    CHECK(fix.at(0).at("line") == 1);
}

TEST_CASE("CheckCommand: --fix writes what is missing, once")
{
    auto const [path, before, after] = GENERATE(table<std::string, std::string, std::string>({
        { "/p/a.endo", "println 1\n", "uses console\n\nprintln 1\n" },
        { "/p/a.endo",
          "#!/usr/bin/env endo\r\n# About.\r\n\r\n# Says it.\r\nprintln 1",
          "#!/usr/bin/env endo\r\n# About.\r\n\r\nuses console\r\n\r\n# Says it.\r\nprintln 1" },
        { "/p/a.endo", "\uFEFFprintln 1\n", "\uFEFFuses console\n\nprintln 1\n" },
        { "/p/a.endo", "uses console, net\nprintln 1\n", "uses console\nprintln 1\n" },
        { "/p/A.endo",
          "let a (s: str): unit = println s\nlet b (s: str): unit = a s\nlet c (s: str): unit = b s\n",
          "let a (s: str): unit\n    uses console = println s\nlet b (s: str): unit\n    uses console = a s\n"
          "let c (s: str): unit\n    uses console = b s\n" },
    }));
    CAPTURE(before);
    auto files = InMemoryFileSystem {};
    files.addFile(path, before);
    auto const outcome = run(files, { "--fix", path.c_str() });
    CHECK(textOf(files, path) == after);
    CHECK_THAT(outcome.err, Catch::Matchers::IsEmpty());
    CHECK(outcome.out.starts_with(std::format("corrected: {}\nok: 1 file, no errors\n", path)));
    CHECK(outcome.status == 0);

    auto const again = run(files, { "--fix", path.c_str() });
    CHECK(textOf(files, path) == after);
    CHECK(again.out.starts_with("ok: 1 file, no errors\n"));
}

TEST_CASE("CheckCommand: --fix corrects a module before what imports it, in any order")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/main.endo", "import Tools\nimport More\nTools.say \"a\"\nMore.shout \"b\"\n");
    files.addFile("/p/More.endo", "import Tools\nlet shout (s: str): unit = Tools.say s\n");
    files.addFile("/p/Tools.endo", std::string { Say });
    auto const args = GENERATE(std::vector { "--fix", "/p/main.endo", "/p/More.endo", "/p/Tools.endo" },
                               std::vector { "--fix", "/p/Tools.endo", "/p/More.endo", "/p/main.endo" },
                               std::vector { "--fix", "/p", "/p/main.endo" });
    auto const outcome = run(files, args);
    CHECK(textOf(files, "/p/Tools.endo") == SaidSay);
    CHECK(textOf(files, "/p/More.endo")
          == "import Tools\nlet shout (s: str): unit\n    uses console = Tools.say s\n");
    CHECK(textOf(files, "/p/main.endo")
          == "uses console\n\nimport Tools\nimport More\nTools.say \"a\"\nMore.shout \"b\"\n");
    CHECK(outcome.out.starts_with(
        "corrected: /p/Tools.endo\ncorrected: /p/More.endo\ncorrected: /p/main.endo\nok: "));
    CHECK_THAT(outcome.err, Catch::Matchers::IsEmpty());
    CHECK(outcome.status == 0);
    CHECK(run(files, args).out.starts_with("ok: "));
}

TEST_CASE("CheckCommand: --fix names a module that is only imported")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/main.endo", "import Tools\nTools.say \"a\"\nprintln 1\n");
    files.addFile("/lib/Tools.endo", std::string { Say });
    auto const outcome = run(files, { "--fix", "/p/main.endo", "--module-path=/lib" });
    CHECK(textOf(files, "/lib/Tools.endo") == Say);
    CHECK(textOf(files, "/p/main.endo") == "uses console\n\nimport Tools\nTools.say \"a\"\nprintln 1\n");
    CHECK(outcome.out.starts_with("corrected: /p/main.endo\n"
                                  "not corrected, since it is only imported: /lib/Tools.endo\n"
                                  "failed: 1 file, 1 error\n"));
    CHECK(outcome.status == 1);
}

TEST_CASE("CheckCommand: --fix leaves alone what it cannot make better")
{
    auto files = InMemoryFileSystem {};
    auto const [path, source, message] = GENERATE(table<std::string, std::string, std::string>({
        // Not a correction of effects: that waits until the types are right.
        { "/p/A.endo", "let say (s: str): unit = println s\nlet x: i64 = \"a\"\n", "" },
        // Once 'say' declares what it does, the 'lazy' is seen to be wrong. Both errors are about 'say', but
        // at different places.
        { "/p/A.endo",
          "let say (s: str): unit = println s\nlet later (s: str): lazy<unit> = lazy (say s)\n",
          "error: this file is not corrected: then it would have another error, in line 3 of the new text at "
          "'say': a 'lazy' has to be pure, but this uses console\n  --> /p/A.endo\n" },
        // The old error would be a greater one.
        { "/p/A.endo",
          "let say (s: str): unit\n    uses net\n  = println s\n"
          "let later (s: str): lazy<unit> = lazy (say s)\n",
          "in line 4 of the new text at 'say': a 'lazy' has to be pure, but this uses console and net\n" },
        // Only a person knows what the comment is about.
        { "/p/a.endo", "uses net, // why\n    env\n\nprintln 1\n", "  fix: write: uses console\n" },
    }));
    CAPTURE(source);
    files.addFile(path, source);
    auto const outcome = run(files, { "--fix", path.c_str() });
    CHECK(textOf(files, path) == source);
    CHECK(outcome.err.contains(message));
    CHECK(outcome.out.starts_with("failed: 1 file, "));
    CHECK(!outcome.out.contains("corrected: "));
    CHECK(outcome.status == 1);
}

TEST_CASE("CheckCommand: --fix says that the other names of a file keep the old text")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "println 1\n");
    files.addFile("/p/b.endo", "println 1\n");
    files.addFile("/p/c.endo", "uses console\n\nprintln 1\n");
    auto settings = CheckSettings {};
    settings.namesOf = [](std::filesystem::path const& path) {
        return path == "/p/b.endo" ? std::uintmax_t { 1 } : std::uintmax_t { 2 };
    };
    CHECK(run(files, { "--fix", "/p" }, settings)
              .out.starts_with("corrected: /p/a.endo; its other names keep the old text\n"
                               "corrected: /p/b.endo\nok: "));
}

TEST_CASE("CheckCommand: --fix leaves errors that it does not know how to correct")
{
    // The error that stays has moved by two lines.
    constexpr auto Source =
        std::string_view { "let mut n = 1\nlet x = lazy (println 1)\nforce x\nprintln n\n" };
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", std::string { Source });
    auto const outcome = run(files, { "--fix", "/p/a.endo" });
    CHECK(textOf(files, "/p/a.endo") == std::format("uses console\n\n{}", Source));
    CHECK(
        outcome.err.starts_with("error: a 'lazy' has to be pure, but this uses console\n  --> /p/a.endo:4:"));
    CHECK(outcome.status == 1);
}

TEST_CASE("CheckCommand: --fix and files that cannot be written")
{
    constexpr auto Main = std::string_view { "import Tools\nTools.say \"a\"\n" };
    auto files = DisturbedFiles { { .path = "/p/Tools.endo", .content = std::string { Say } },
                                  { .path = "/p/main.endo", .content = std::string { Main } },
                                  { .path = "/p/other.endo", .content = "println 1\n" } };
    SECTION("nothing can take its place")
    {
        files.unwritable = "/p/Tools.endo";
        auto const outcome = run(files, { "--fix", "/p" });
        CHECK(outcome.status == 2);
        CHECK(outcome.err.starts_with(
            "error: this file cannot be written: no space left on device\n  --> /p/Tools.endo\n"));
        CHECK(textOf(files, "/p/Tools.endo") == Say);
        // The others are done, for the module as it is.
        CHECK(outcome.out.starts_with("corrected: /p/other.endo\nfailed: 3 files, "));
        CHECK(textOf(files, "/p/other.endo") == "uses console\n\nprintln 1\n");
        CHECK(files.listDirectory("/p").value().size() == 3);
    }
    SECTION("another program changes it")
    {
        files.changesAfterReading = "/p/other.endo";
        auto const outcome = run(files, { "--fix", "/p/other.endo" });
        CHECK(outcome.status == 2);
        CHECK(outcome.err.contains("another program has changed it meanwhile"));
        CHECK(textOf(files, "/p/other.endo") == "println \"new\"\n");
    }
}

TEST_CASE("CheckCommand: a file that --fix cannot write is never ok")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "uses console, net\n\nprintln 1\n", std::filesystem::perms::owner_read);
    auto const outcome = run(files, { "--fix", "/p/a.endo" });
    CHECK(outcome.out.starts_with("failed: 1 file, no errors, 1 warning, 1 not corrected\n"));
    CHECK(outcome.status == 2);
}

TEST_CASE("CheckCommand: --fix on real files")
{
    auto const& files = core::platform::NativeFileSystem::instance();
    auto const root = core::testing::ScopedTempDir { "endo_check_fix" };
    auto const pathOf = [&](std::string_view name) {
        return (root.path() / name).generic_string();
    };
    auto const tools = pathOf("Tools.endo");
    auto const main = pathOf("main.endo");
    auto const other = pathOf("other.endo");
    auto const right = pathOf("right.endo");
    constexpr auto Main = std::string_view { "import Tools\nTools.say \"a\"\n" };
    REQUIRE(files.writeFile(tools, Say).has_value());
    REQUIRE(files.writeFile(main, Main).has_value());
    REQUIRE(files.writeFile(other, "println 1\n").has_value());
    REQUIRE(files.writeFile(right, "uses console\nprintln 1\n").has_value());
    auto const folder = root.path().generic_string();
    auto const entries = [&] {
        return files.listDirectory(root.path()).value().size();
    };

    SECTION("a file that is right is not touched")
    {
        auto const past = std::filesystem::last_write_time(right) - std::chrono::hours { 1 };
        std::filesystem::last_write_time(right, past);
        auto const outcome = run(files, { "--fix", folder.c_str() });
        CHECK(outcome.status == 0);
        CHECK(!outcome.out.contains("right.endo"));
        CHECK((std::filesystem::last_write_time(right) == past));
        CHECK(textOf(files, main) == std::format("uses console\n\n{}", Main));
    }
    SECTION("a link stays one, and the file keeps its permissions")
    {
        auto const link = pathOf("link.endo");
        auto error = std::error_code {};
        std::filesystem::create_symlink(other, link, error);
        if (error)
            SKIP("this system does not let the user make links");
        auto const permissions = files.permissions(other).value() | std::filesystem::perms::owner_exec;
        REQUIRE(files.setPermissions(other, permissions).has_value());
        CHECK(run(files, { "--fix", link.c_str(), other.c_str() }).status == 0);
        CHECK(std::filesystem::is_symlink(link));
        CHECK(textOf(files, other) == "uses console\n\nprintln 1\n");
        CHECK(files.permissions(other).value() == permissions);
        CHECK(entries() == 5);
    }
    SECTION("a file that is a module under another name")
    {
        auto error = std::error_code {};
        std::filesystem::create_symlink(other, pathOf("Alias.endo"), error);
        if (error)
            SKIP("this system does not let the user make links");
        auto const outcome = run(files, { "--fix", folder.c_str() });
        CHECK(outcome.status == 1);
        CHECK(outcome.err.contains("it is a module under one name"));
        CHECK(textOf(files, other) == "println 1\n");
        CHECK(textOf(files, tools) == SaidSay);
    }
    if (!std::filesystem::exists(root.path() / "Alias.endo")
        && !std::filesystem::exists(root.path() / "link.endo"))
        CHECK(entries() == 4);
}

TEST_CASE("CheckCommand: --signatures writes a file for each module")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/Tools.endo", std::string { SaidSay });
    files.addFile("/p/sub/More.endo", "import Tools\nlet two (): i64 = 2\nlet x = Tools.y\n");
    files.addFile("/p/sub/Tools.endo", "let y = 1\n");
    files.addFile("/p/deploy.endo", WithTypeError);
    constexpr auto Header = endo::frontend::SignatureHeader;
    auto const outcome = run(files, { "--signatures", "/p", "/p/Tools.endo" });
    CHECK_THAT(outcome.err, Catch::Matchers::IsEmpty());
    CHECK(outcome.out
          == "written: /p/Tools.endoi\nwritten: /p/sub/More.endoi\nwritten: /p/sub/Tools.endoi\n"
             "ok: 3 files, no errors\n");
    CHECK(outcome.status == 0);
    CHECK(textOf(files, "/p/Tools.endoi")
          == std::format("{}\n\nval say : (s: str) -> unit uses console\n", Header));
    CHECK(textOf(files, "/p/sub/More.endoi")
          == std::format("{}\n\nval two : unit -> i64\nval x : i64\n", Header));
    CHECK_FALSE(files.exists("/p/deploy.endoi"));

    // The second time, nothing is new.
    CHECK(run(files, { "--signatures", "/p" }).out == "ok: 3 files, no errors\n");
    CHECK_THAT(run(files, { "/p/Tools.endo", "/p/sub" }).err, Catch::Matchers::IsEmpty());
}

TEST_CASE("CheckCommand: signatures that are out of date")
{
    auto files = InMemoryFileSystem {};
    files.addFile("/p/Tools.endo", "let y = 1\n");
    files.addFile("/p/main.endo", "import Tools\nignore Tools.y\n");
    REQUIRE(run(files, { "--signatures", "/p" }).status == 0);
    REQUIRE(files.writeFile("/p/Tools.endo", "let y = \"a\"\n").has_value());

    auto const outcome = run(files, { "/p/Tools.endo" });
    CHECK(outcome.err
          == "warning: 'Tools.endoi' is out of date\n  --> /p/Tools.endo\n"
             "  fix: run: endo check --signatures /p/Tools.endo\n");
    CHECK(outcome.out == complete("ok: 1 file, no errors, 1 warning\n"));
    CHECK(outcome.status == 0);
    // Who only imports it is not told.
    CHECK_THAT(run(files, { "/p/main.endo" }).err, Catch::Matchers::IsEmpty());

    auto const old = textOf(files, "/p/Tools.endoi");
    constexpr auto MayBe =
        std::string_view { "warning: 'Tools.endoi' may be out of date\n  --> /p/Tools.endo\n"
                           "  fix: run: endo check --fix /p/Tools.endo\n" };
    SECTION("they can be written again")
    {
        CHECK(run(files, { "--signatures", "/p" }).out.starts_with("written: /p/Tools.endoi\n"));
        CHECK_THAT(run(files, { "/p" }).err, Catch::Matchers::IsEmpty());
    }
    SECTION("a module with an error keeps them")
    {
        for (auto const* const source: { WithTypeError, "let f (s: str): unit = println s\n" })
        {
            REQUIRE(files.writeFile("/p/Tools.endo", source).has_value());
            auto const faulty = run(files, { "--signatures", "/p/Tools.endo" });
            CHECK(faulty.status == 1);
            CHECK(faulty.out.starts_with("failed: 1 file, "));
            CHECK(textOf(files, "/p/Tools.endoi") == old);
            CHECK(faulty.err.ends_with(MayBe));
            // Also if nobody has asked for effects, so that the module seems to be right.
            CHECK(run(files, { "/p/Tools.endo" }).err.ends_with(MayBe));
        }
    }
    SECTION("so does one that imports a module with an error")
    {
        files.addFile("/p/Bad.endo", WithTypeError);
        REQUIRE(files.writeFile("/p/Tools.endo", "import Bad\nlet y = 2.0\n").has_value());
        auto const faulty = run(files, { "--signatures", "/p/Tools.endo" });
        CHECK(faulty.status == 1);
        CHECK(faulty.err.contains(MayBe));
        CHECK(textOf(files, "/p/Tools.endoi") == old);
    }
    SECTION("--fix comes first")
    {
        REQUIRE(files.writeFile("/p/Tools.endo", Say).has_value());
        auto const fixed = run(files, { "--signatures", "--fix", "/p/Tools.endo" });
        CHECK(fixed.out.starts_with("corrected: /p/Tools.endo\nwritten: /p/Tools.endoi\nok: "));
        CHECK(textOf(files, "/p/Tools.endoi").ends_with("val say : (s: str) -> unit uses console\n"));
    }
}

TEST_CASE("CheckCommand: --signatures and files that cannot be written")
{
    constexpr auto Own = std::string_view { "val y : i64\n" };
    auto files = DisturbedFiles { { .path = "/p/Tools.endo", .content = "let y = 1\n" },
                                  { .path = "/s/a.endo", .content = "println 1\n" } };
    SECTION("somebody else has written it")
    {
        REQUIRE(files.writeFile("/p/Tools.endoi", Own).has_value());
        auto const outcome = run(files, { "--signatures", "/p" });
        CHECK(
            outcome.err
            == "error: this file cannot be written: 'endo check --signatures' has not written it; delete it "
               "first\n  --> /p/Tools.endoi\n");
        CHECK(outcome.status == 2);
        CHECK(textOf(files, "/p/Tools.endoi") == Own);
    }
    SECTION("nothing can take its place")
    {
        files.unwritable = "/p/Tools.endoi";
        auto const outcome = run(files, { "--signatures", "/p" });
        CHECK(outcome.err
              == "error: this file cannot be written: no space left on device\n  --> /p/Tools.endoi\n");
        CHECK(outcome.status == 2);
        CHECK(files.listDirectory("/p").value().size() == 1);
    }
    SECTION("a folder without modules")
    {
        auto const outcome = run(files, { "--signatures", "/s" });
        CHECK(outcome.err == "error: there is no module in this folder\n  --> /s\n");
        CHECK(outcome.status == 2);
    }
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

namespace
{

/// Gives the same verdict for every question, and counts them.
class ScriptedSolver final: public endo::verifier::Solver
{
  public:
    ScriptedSolver(endo::verifier::Verdict verdict, int& questions):
        _verdict { std::move(verdict) }, _questions { questions }
    {
    }

    [[nodiscard]] std::string identity() const override { return "scripted"; }

    [[nodiscard]] std::expected<endo::verifier::Verdict, endo::verifier::SolverError> decide(
        endo::verifier::Terms const& /*terms*/, endo::verifier::Question const& /*question*/) override
    {
        ++_questions;
        return _verdict;
    }

  private:
    endo::verifier::Verdict _verdict;
    int& _questions;
};

/// @return Settings with a solver that always says the same.
[[nodiscard]] CheckSettings withSolver(endo::verifier::Verdict const& verdict, int& questions)
{
    auto settings = CheckSettings {};
    settings.solvers.push_back(
        { .name = "scripted", .help = "Always says the same", .open = [&questions, verdict] {
             return std::make_unique<ScriptedSolver>(verdict, questions);
         } });
    return settings;
}

} // namespace

TEST_CASE("CheckCommand: what is proven")
{
    using endo::verifier::Answer;
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "uses console\nlet half (n: i64): i64 = n / 2\nprintln (half 4)\n");
    auto questions = 0;

    auto const proven = withSolver({ .answer = Answer::Proven, .example = {}, .reason = {} }, questions);
    auto const good = run(files, { "/p/a.endo", "--prove" }, proven);
    CHECK_THAT(good.err, Catch::Matchers::IsEmpty());
    CHECK(good.out == "ok: 1 file, no errors\nproven: 2 places cannot fail\n");
    CHECK(good.status == 0);
    CHECK(questions > 0);

    // Only who asks for it waits for a solver.
    questions = 0;
    CHECK(run(files, { "/p/a.endo" }, proven).out.contains("places still need a proof"));
    CHECK(questions == 0);
}

TEST_CASE("CheckCommand: what is not proven is an error")
{
    using endo::verifier::Answer;
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "let div (a: u8) (b: u8): u8 = a / b\n");
    auto questions = 0;

    auto const wrong =
        run(files,
            { "/p/a.endo", "--prove" },
            withSolver({ .answer = Answer::Disproven,
                         .example = { { .name = "a", .value = "1" }, { .name = "b", .value = "0" } },
                         .reason = {} },
                       questions));
    CHECK(wrong.err
          == "error: this can divide by zero, for example with a = 1, b = 0\n"
             "  --> /p/a.endo:1:31\n"
             "  | let div (a: u8) (b: u8): u8 = a / b\n"
             "                                  ^^^^^\n"
             "  fix: look first whether the divisor is 0\n");
    CHECK(wrong.out.starts_with("failed: 1 file, 1 error\n"));
    CHECK(wrong.status == 1);

    // A solver that gives up proves nothing.
    auto const open = run(
        files,
        { "/p/a.endo", "--prove", "--json" },
        withSolver({ .answer = Answer::Unknown, .example = {}, .reason = "it took too long" }, questions));
    CHECK(open.status == 1);
    CHECK(nlohmann::json::parse(open.out).at("files").at(0).at("diagnostics").at(0).at("message")
          == "nothing proves that this cannot divide by zero: it took too long");

    // Nor does one that is not there.
    auto const missing = run(files, { "/p/a.endo", "--prove" }, CheckSettings {});
    CHECK(missing.status == 2);
    CHECK(missing.err.contains("a proof needs the solver Z3"));
}

TEST_CASE("CheckCommand: which solver is asked")
{
    using endo::verifier::Answer;
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "uses console\nlet half (n: i64): i64 = n / 2\nprintln (half 4)\n");
    auto ofFirst = 0;
    auto ofSecond = 0;
    auto settings = withSolver({ .answer = Answer::Proven, .example = {}, .reason = {} }, ofFirst);
    auto other =
        withSolver({ .answer = Answer::Proven, .example = {}, .reason = {} }, ofSecond).solvers.front();
    other.name = "other";
    settings.solvers.push_back(std::move(other));

    CHECK(run(files, { "/p/a.endo", "--prove" }, settings).status == 0);
    CHECK((ofFirst > 0 && ofSecond == 0));
    ofFirst = 0;
    CHECK(run(files, { "/p/a.endo", "--prove", "--solver", "other" }, settings).status == 0);
    CHECK((ofFirst == 0 && ofSecond > 0));

    auto const unknown = run(files, { "/p/a.endo", "--prove", "--solver=cvc5" }, settings);
    CHECK(unknown.status == 2);
    CHECK(unknown.err.contains("there is no solver 'cvc5', only 'scripted', 'other'"));
    // It would do nothing.
    auto const alone = run(files, { "/p/a.endo", "--solver=other" }, settings);
    CHECK(alone.status == 2);
    CHECK(alone.err.contains("'--solver' needs '--prove'"));
    CHECK(run(files, { "--help" }, settings).out.contains("  other              Always says the same\n"));
}

TEST_CASE("CheckCommand: what no proof is about is an error too")
{
    using endo::verifier::Answer;
    auto files = InMemoryFileSystem {};
    auto questions = 0;
    auto const proven = withSolver({ .answer = Answer::Proven, .example = {}, .reason = {} }, questions);
    auto const outputWith = [&](auto const& solver, std::string_view source) {
        REQUIRE(files.writeFile("/p/a.endo", std::string { source }).has_value());
        auto const outcome = run(files, { "/p/a.endo", "--prove" }, solver);
        CHECK(outcome.status == (outcome.err.empty() ? 0 : 1));
        return outcome.err.substr(0, outcome.err.find('\n'));
    };
    auto const outputFor = [&](std::string_view source) {
        return outputWith(proven, source);
    };

    // What repeats ends without a measure only if a guess is proven.
    auto const unknown = withSolver({ .answer = Answer::Unknown, .example = {}, .reason = {} }, questions);
    constexpr auto Loop = std::string_view { "let f (n: bigint) =\n    let mut k = n\n    while k > 0 do\n" };
    constexpr auto Recursion =
        std::string_view { "let rec f (n: bigint): bigint = if n < 1 then n else f (n - 1)\n" };
    auto const loop = std::format("{}        k <- k - 1\n    k\n", Loop);
    CHECK(outputWith(unknown, loop) == "error: nothing proves that this loop ends");
    CHECK(outputWith(unknown, Recursion) == "error: nothing proves that 'f' ends");
    CHECK(outputFor(loop).empty());
    CHECK(outputFor(Recursion).empty());
    CHECK(outputFor(std::format("{}        decreases k\n        k <- k - 1\n    k\n", Loop)).empty());
    // Who says so may go on for ever.
    CHECK(outputFor("let rec f (n: i64): i64 uses diverge\n  = f (n + 1)\n").empty());
    // Conditions that the running program does not check either
    CHECK(outputFor("let f (xs: option<(i64 where self > 0)>) = xs\n")
          == "error: nothing can be proven here, since a condition is not checked yet");
}

TEST_CASE("CheckCommand: a file that asks for a proof is proven without an option")
{
    using endo::verifier::Answer;
    auto files = InMemoryFileSystem {};
    files.addFile("/p/a.endo", "requires proof\nlet f (n: i64) =\n    assume n > 0 because \"so\"\n    n\n");
    files.addFile("/p/b.endo", "let half (n: i64): i64 = n / 2\n");
    auto questions = 0;
    auto const open =
        withSolver({ .answer = Answer::Unknown, .example = {}, .reason = "it is hard" }, questions);
    auto const both = run(files, { "/p/a.endo", "/p/b.endo" }, open);
    CHECK(both.status == 1);
    CHECK(both.err.contains("nothing proves this 'assume'"));
    CHECK_FALSE(both.err.contains("b.endo"));
    CHECK(questions == 1);
    CHECK(run(files, { "/p/a.endo" }, CheckSettings {}).status == 2);
}
