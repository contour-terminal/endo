// SPDX-License-Identifier: Apache-2.0
#include <core/platform/testing/TestProcessEnvironment.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "IsolineRunner.hpp"
#include "TestFileParser.hpp"
#include "TestProcesses.hpp"
#include "TestReporter.hpp"
#include <platform/Process.hpp>
#include <platform/testing/MockProcessManager.hpp>

using namespace endo::test;

namespace
{

/// Writes a test file, reads it as endo-test does, and runs it.
/// @param effects Whether effects are checked. The programs here are about other things.
[[nodiscard]] TestResult resultOf(std::string_view text,
                                  endo::frontend::EffectChecks effects = endo::frontend::EffectChecks::Off)
{
    auto const folder = core::testing::ScopedTempDir { "endo_test_runner" };
    auto const path = folder / "t.endo";
    std::ofstream { path, std::ios::binary } << text;
    auto const test = TestFileParser::parse(path, "t.endo");
    REQUIRE(test.has_value());
    CHECK(test->mode == TestMode::Isoline);
    auto result = runOnIsoline(*test, effects);
    result.testFile = nullptr; // It ends here.
    return result;
}

} // namespace

TEST_CASE("IsolineRunner.output_and_exit_code_decide")
{
    CHECK(resultOf("# mode: check\n# expect: 5\nprintln 5").outcome == TestOutcome::Pass);
    CHECK(resultOf("# mode: isoline\n# expect: 5\n# expect-exit: 3\nprintln 5\nexit 3").outcome
          == TestOutcome::Pass);

    auto const other = resultOf("# mode: isoline\n# expect: 6\nprintln 5");
    CHECK(other.outcome == TestOutcome::Fail);
    CHECK(other.failureMessage.contains("Expected: \"6\""));
    CHECK(resultOf("# mode: isoline\nprintln 5\nexit 3").outcome == TestOutcome::Fail);

    // The message has the line of the file, with its directives.
    auto const failed = resultOf("# mode: isoline\nlet f (n: i64) = 1 / n\nprintln (f 0)");
    CHECK(failed.outcome == TestOutcome::Fail);
    CHECK(failed.failureMessage.contains("t.endo:2:"));
}

TEST_CASE("IsolineRunner.effects_are_checked")
{
    using enum endo::frontend::EffectChecks;
    CHECK(resultOf("# mode: check\n# expect: 5\nuses console\nprintln 5", On).outcome == TestOutcome::Pass);
    CHECK(resultOf("# mode: check\n# expect-error: this script uses console\nprintln 5", On).outcome
          == TestOutcome::Pass);
    CHECK(resultOf("# mode: check\n# expect: 5\nprintln 5", On).outcome == TestOutcome::Fail);
}

TEST_CASE("IsolineRunner.only_the_expected_error_passes")
{
    CHECK(resultOf("# mode: check\n# expect-error: expected str\nlet x: str = 1").outcome
          == TestOutcome::Pass);
    CHECK(resultOf("# mode: check\n# expect-parse-error: {name}\nprintln \"$name\"").outcome
          == TestOutcome::Pass);
    CHECK(resultOf("# mode: check\n# expect-error: something else\nlet x: str = 1").outcome
          == TestOutcome::Fail);
    CHECK(resultOf("# mode: check\n# expect-error: expected str\nprintln 1").outcome == TestOutcome::Fail);
    CHECK(resultOf("# mode: check\nlet x: str = 1").outcome == TestOutcome::Fail);
}

TEST_CASE("IsolineRunner.errors_are_compared_exactly")
{
    // Not with the name of the file.
    CHECK(resultOf("# mode: check\n# expect-error: t.endo\nlet x: str = 1").outcome == TestOutcome::Fail);
    // Each kind of error has its directive.
    CHECK(resultOf("# mode: check\n# expect-parse-error: expected str\nlet x: str = 1").outcome
          == TestOutcome::Fail);
    CHECK(resultOf("# mode: check\n# expect-error: {name}\nprintln \"$name\"").outcome == TestOutcome::Fail);
    // All errors have to be expected.
    auto const two = std::string { "let x: str = 1\nlet y: bool = 1" };
    CHECK(resultOf("# mode: check\n# expect-error: expected str\n" + two).outcome == TestOutcome::Fail);
    CHECK(
        resultOf("# mode: check\n# expect-error: expected str\n# expect-error: expected bool\n" + two).outcome
        == TestOutcome::Pass);
}

TEST_CASE("IsolineRunner.a_program_that_is_stopped_fails")
{
    // The process of such a program ends with 1.
    auto const result =
        resultOf("# mode: check\n# expect-exit: 1\nlet rec f (x: i64): i64 = f x + f x\nprintln (f 1)");
    CHECK(result.outcome == TestOutcome::Fail);
    CHECK(result.failureMessage.starts_with("The program was stopped: "));
}

TEST_CASE("IsolineRunner.output_must_be_expected")
{
    auto const result = resultOf("# mode: check\nprintln 5");
    CHECK(result.outcome == TestOutcome::Fail);
    CHECK(result.failureMessage.contains("\"5\\n\""));
    CHECK(resultOf("# mode: check\nlet x = 5").outcome == TestOutcome::Pass);
    CHECK(resultOf("# mode: check\n# expect-nonempty:\nprintln 5").outcome == TestOutcome::Pass);
    CHECK(resultOf("# mode: check\n# expect-nonempty\nprintln 5").outcome == TestOutcome::Pass);
    CHECK(resultOf("# mode: check\n# expect-nonempty\nlet x = 5").outcome == TestOutcome::Fail);
}

TEST_CASE("IsolineRunner.what_is_not_supported_is_skipped")
{
    auto const missing = resultOf("# mode: check\n# session-separator: ---\n# unused-detection:\nprintln 1");
    CHECK(missing.outcome == TestOutcome::Skip);
    CHECK(missing.skipReasons.size() == 2);

    // Once clauses are compiled, something else takes their place.
    auto const source = std::string { "let f (x: i64): i64\n    requires x > 0\n    = x\nignore (f 1)" };
    auto const skipped = resultOf("# mode: check\n" + source);
    CHECK(skipped.outcome == TestOutcome::Skip);
    CHECK(skipped.skipReasons == std::vector<std::string> { "not supported yet: the clauses requires" });
    CHECK(resultOf("# mode: check\n# expect-error: any\n" + source).outcome == TestOutcome::Fail);
}

TEST_CASE("IsolineRunner.the_clipboard_is_a_scripted_terminal")
{
    auto const clip = [](std::string_view directives, std::string_view arguments) {
        return resultOf(
            std::format("# mode: check\n{}uses console, process\n\n& clip {}", directives, arguments));
    };

    CHECK(clip("# expect-clipboard: a b\n", "a b").outcome == TestOutcome::Pass);
    auto const other = clip("# expect-clipboard: a\n", "b");
    CHECK(other.outcome == TestOutcome::Fail);
    CHECK(other.failureMessage.contains("Clipboard mismatch"));

    constexpr auto Rich = "# mock-clipboard: osc5522\n# expect-clipboard-type: text/html\n"
                          "# expect-clipboard-target: primary\n";
    CHECK(clip(Rich, "-p -t text/html x").outcome == TestOutcome::Pass);
    CHECK(clip(Rich, "-t text/html x").failureMessage.contains("Clipboard target mismatch"));
    CHECK(clip(Rich, "-p x").failureMessage.contains("Clipboard MIME type mismatch"));

    CHECK(clip("# mock-clipboard: none\n# expect-exit: 1\n", "x").outcome == TestOutcome::Pass);
    CHECK(clip("# mock-clipboard: nope\n", "x").failureMessage.contains("Unknown mock-clipboard"));
}

TEST_CASE("IsolineRunner.variables_and_programs_of_a_test")
{
    auto const passes = [](std::string const& text) {
        auto const result = resultOf("# mode: check\n" + text);
        CAPTURE(text, result.failureMessage);
        CHECK(result.outcome == TestOutcome::Pass);
    };
    passes("# mock-env: A=x\n# mock-env: E=\n# expect: Some \"x\"\n# expect: Some \"\"\nprintln (env "
           "\"A\")\nprintln (env \"E\")");
    passes("# expect-env: B=2\nEnv.set \"B\" \"2\"");
    passes("# mock-cwd: /x\n# expect: 1\nprintln 1");
    // Nothing else is found, also if it is in PATH.
    passes("# mock-which: git=/no/git\n# expect: Some \"/no/git\"\n# expect: None\nprintln (which "
           "\"git\")\nprintln (which \"cat\")");
    passes("# expect-expr: _ |> contains \"a_b\"\n# expect-expr: byte_length _ == 5\nprintln \"\\\"a_b$\"");

    CHECK(resultOf("# mode: check\n# expect-env: B=2\nEnv.set \"B\" \"3\"").outcome == TestOutcome::Fail);
    CHECK(resultOf("# mode: check\n# expect-expr: _ == \"x\"\nprintln \"y\"").outcome == TestOutcome::Fail);
    CHECK(resultOf("# mode: check\n# expect-expr: _ + 1\nprintln \"y\"").outcome == TestOutcome::Fail);
}

TEST_CASE("IsolineRunner.a_test_never_sees_the_real_home_directory")
{
    // It has an empty one, on Windows too.
    for (auto const* const name: { "HOME", "USERPROFILE" })
    {
        auto const result = resultOf(
            std::format("# mode: check\n# expect: Ok []\nprintln (ls (env \"{}\" ?| \"none\"))", name));
        CAPTURE(name, result.failureMessage);
        CHECK(result.outcome == TestOutcome::Pass);
    }
    CHECK(resultOf("# mode: check\n# expect: Ok []\nprintln (ls (Command.home \"\"))").outcome
          == TestOutcome::Pass);
    CHECK(resultOf("# mode: check\n# mock-env: HOME=/h\n# expect: /h\nprintln (Command.home \"\")").outcome
          == TestOutcome::Pass);

    // Nor do the programs that it starts.
    auto manager = endo::platform::testing::MockProcessManager {};
    auto const variables =
        core::platform::testing::TestProcessEnvironment { { { "HOME", "/h" }, { "A", "1" }, { "B", "2" } } };
    auto processes = TestProcesses { manager, variables, { "HOME", "A", "Missing" } };
    auto config = endo::platform::SpawnConfig {};
    config.environmentOverlay = { { "A", "own" } };
    REQUIRE(processes.spawn(config).has_value());
    CHECK(manager.spawnedConfigs().front().environmentOverlay
          == endo::platform::EnvironmentOverlay { { "A", "own" }, { "HOME", "/h" } });
}

TEST_CASE("IsolineRunner.a_test_can_have_files_and_processes_of_its_own")
{
    auto const system = std::string { "# mode: check\n# mock-system: structured\n" };
    auto const passes = [&](std::string const& text) {
        auto const result = resultOf(system + text);
        CAPTURE(text, result.failureMessage);
        CHECK(result.outcome == TestOutcome::Pass);
    };
    passes("# expect: [\"docs\"; \"hello.txt\"; \"script.sh\"]\nprintln ((ls \".\")? |> map (_.name))");
    passes("# expect: [\"/tmp/hello.txt\"]\nprintln ((ls \"*.txt\")? |> map (_.path))");
    passes("# expect: [4096; 42; 256]\nprintln ((ls \"/tmp\")? |> map (_.size.bytes))");
    passes("# expect: [\"rwxr-xr-x\"; \"rw-r--r--\"; \"rwxr-xr-x\"]\nprintln ((ls \".\")? |> map (fun f -> "
           "formatMode f.mode))");
    passes("# expect: [1700000000; 1700001000; 1700002000]\nprintln ((ls \".\")? |> map (_.mtime.epoch))");
    passes("# expect: [1; 42; 100]\nprintln (ps () |> map (_.pid))");
    // Nothing gets a signal, not even a real process with this number.
    passes(
        "# expect: Ok ()\n# expect: Error \"cannot send signal 15 to process 43: there is no such process\"\n"
        "println (Process.kill 42)\nprintln (Process.kill 43)");
    CHECK(resultOf("# mode: check\n# mock-system: other\nlet x = 1").outcome == TestOutcome::Fail);
}

TEST_CASE("IsolineRunner.a_test_can_have_several_files")
{
    auto const module = std::string {
        "# mode: check\n# expect: 9\n# aux-file: Tools/Math.endo\nlet square (x: bigint): bigint = "
        "x * x\n# main-file:\nimport Tools.Math\n"
    };
    CHECK(resultOf(module + "println (Tools.Math.square 3)").outcome == TestOutcome::Pass);
    // The places are those of the whole file.
    auto const mistake = resultOf(module + "let x: str = 1");
    CHECK(mistake.outcome == TestOutcome::Fail);
    CHECK(mistake.failureMessage.contains("t.endo:7:14: "));

    // As if the test were typed behind the file.
    auto const file = std::string { "# source-file: data/completers/claude.endo\n" };
    auto const joined = resultOf("# mode: check\n" + file
                                 + "# expect-nonempty:\nuses console\nprintln (claude_complete [] \"-\")");
    CAPTURE(joined.failureMessage);
    CHECK(joined.outcome == TestOutcome::Pass);
}

TEST_CASE("IsolineRunner.relative_paths_start_in_the_folder_of_the_test")
{
    auto const before = std::filesystem::current_path();
    auto const run = [](std::string const& expected, std::string const& program) {
        return resultOf("# mode: check\n" + expected
                        + "# aux-file: in/a.txt\none\n# main-file:\nuses console\n" + program);
    };
    auto const passes = [&](std::string const& expected, std::string const& program) {
        auto const result = run(expected, program);
        CAPTURE(program, result.failureMessage);
        CHECK(result.outcome == TestOutcome::Pass);
    };
    passes("# expect: true\n# expect: false\n",
           "println (File.exists \"in/a.txt\")\nprintln (File.exists \"a.txt\")");
    passes("# expect: [\"a.txt\"]\n", R"(println ((ls "in")? |> map (_.name)))");
#if !defined(_WIN32)
    passes("# expect: one\n", R"((exec "/bin/cat" ["in/a.txt"])?)");
#endif

    // Patterns, redirects and commands.
    passes("# expect: one\n", "& cat in/*.txt > copy\n& cat < copy");
    passes("# expect: in\n# expect: in/a.txt\n# expect: in/b.txt\n", "& touch in/b.txt\n& find in | sort");
    // An auxiliary file has no line break at its end.
    passes("# expect: one\n# expect: true\n",
           "& cd in\n& cat a.txt\nprintln \"\"\nprintln (File.exists \"a.txt\")");
    CHECK(std::filesystem::current_path() == before);
}

TEST_CASE("IsolineRunner.an_auxiliary_file_comes_first")
{
    // `ssh.endo` imports SshHosts, which is also beside it.
    auto const result = resultOf("# mode: check\n# source-file: data/completers/ssh.endo\n"
                                 "# expect: [\"mine\"]\n# aux-file: SshHosts.endo\n"
                                 "let ssh_hosts (): list<str> = [\"mine\"]\n# main-file:\nuses console\n"
                                 "println (ssh_complete [] \"\" |> map Completion.text)");
    CAPTURE(result.failureMessage);
    CHECK(result.outcome == TestOutcome::Pass);
}

TEST_CASE("IsolineRunner.lines_can_end_as_on_windows")
{
    auto const withCarriageReturns = [](std::string_view text) {
        auto result = std::string {};
        for (auto const character: text)
            result += character == '\n' ? std::string { "\r\n" } : std::string { character };
        return result;
    };
    auto const folder = core::testing::ScopedTempDir { "endo_test_lines" };
    std::ofstream { folder / "first.endo", std::ios::binary }
        << withCarriageReturns("uses console\nlet twice (x: bigint): bigint = x * 2\n");
    // The two `uses` become one line. An absolute path counts as it is.
    auto const test = std::format("# mode: check\n# source-file: {}/first.endo\n# expect: 4\n"
                                  "# aux-file: M.endo\nlet two: bigint = 2\n# main-file:\n"
                                  "uses console\nimport M\nprintln (twice M.two)\n",
                                  folder.string());
    auto const result = resultOf(withCarriageReturns(test));
    CAPTURE(result.failureMessage);
    CHECK(result.outcome == TestOutcome::Pass);
}

TEST_CASE("IsolineRunner.a_test_can_be_for_one_system")
{
    auto const posix = resultOf("# mode: check\n# only-on: posix\n# expect: 1\nprintln 1");
    auto const windows = resultOf("# mode: check\n# only-on: windows\n# expect: 1\nprintln 1");
    CHECK((posix.outcome == TestOutcome::Pass) != (windows.outcome == TestOutcome::Pass));
    CHECK(posix.isForOtherSystem != windows.isForOtherSystem);
    CHECK((posix.isForOtherSystem ? posix : windows).outcome == TestOutcome::Skip);
    CHECK(resultOf("# mode: check\n# only-on: other\nlet x = 1").outcome == TestOutcome::Fail);
}

TEST_CASE("IsolineRunner.a_test_can_be_a_file_of_the_session")
{
    auto const resultAs = [](std::string_view kind, std::string_view text) {
        auto result = resultOf(std::format("# mode: check\n# session-file: {}\n{}", kind, text));
        CAPTURE(kind, text, result.failureMessage);
        return result;
    };
    // Only such a file has the properties of the shell.
    auto const setting = std::string_view { "Prompt.spacing <- 0" };
    for (auto const* const kind: { "init", "directory-config" })
    {
        CAPTURE(kind);
        auto const result = resultAs(kind, setting);
        CHECK(result.outcome == TestOutcome::Pass);
        CHECK(resultAs(kind, "# expect-error: expected i64, got bool\nPrompt.spacing <- true").outcome
              == TestOutcome::Pass);
    }
    CHECK(resultAs("completer", std::format("# expect-error: a completer cannot set\n{}", setting)).outcome
          == TestOutcome::Pass);
    CHECK(resultOf(std::format("# mode: check\n# expect-error: belongs to the shell\n{}", setting)).outcome
          == TestOutcome::Pass);

    // It runs like any other, and finds the modules beside the test.
    for (auto const* const kind: { "init", "directory-config", "completer" })
    {
        CAPTURE(kind);
        auto const result =
            resultAs(kind,
                     "# expect: 1\n# aux-file: Helpers.endo\nlet one (): i64 = 1\n# main-file:\n"
                     "import Helpers\nprintln (Helpers.one ())");
        CAPTURE(result.failureMessage);
        CHECK(result.outcome == TestOutcome::Pass);
    }

    auto const unknown = resultAs("prompt", "let x = 1");
    CHECK(unknown.outcome == TestOutcome::Fail);
    CHECK(unknown.failureMessage == "there is no session-file 'prompt'");
}

TEST_CASE("IsolineRunner.warnings_are_compared_if_expected")
{
    auto const source = std::string {
        "let f (b: bool) =\n    match b with\n    | _ -> 1\n    | true -> 2\nprintln (f true)"
    };
    auto const silent = resultOf("# mode: check\n# expect: 1\n" + source);
    CHECK(silent.outcome == TestOutcome::Pass);
    REQUIRE(silent.notes.size() == 1);
    CHECK(silent.notes.front().contains("warning: this pattern is never reached"));

    auto const expected = resultOf("# mode: check\n# expect: 1\n# expect-warning: never reached\n" + source);
    CHECK(expected.outcome == TestOutcome::Pass);
    CHECK(expected.notes.empty());
    CHECK(resultOf("# mode: check\n# expect: 1\n# expect-warning: something else\n" + source).outcome
          == TestOutcome::Fail);
}

TEST_CASE("TestReporter.skipped_tests_are_grouped_by_reason")
{
    auto const skipped = [](std::vector<std::string> reasons) {
        auto result = TestResult {};
        result.outcome = TestOutcome::Skip;
        result.skipReasons = std::move(reasons);
        return result;
    };
    auto const groups =
        groupSkips({ skipped({ "a", "b" }), skipped({ "b" }), TestResult {}, skipped({ "b", "b" }) });
    REQUIRE(groups.size() == 2);
    CHECK(groups[0].reason == "b");
    CHECK(groups[0].tests == 3);
    CHECK(groups[0].alone == 2);
    CHECK(groups[1].reason == "a");
    CHECK(groups[1].tests == 1);
    CHECK(groups[1].alone == 0);
}
