// SPDX-License-Identifier: Apache-2.0
// A word that comes from a value is never an option, never `--`, and never the `-` for standard input.
// These run in a file system in memory and with processes that only note what they are sent.
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <commands/BuiltinProcess.hpp>
#include <commands/InlineArgParser.hpp>
#include <commands/TestServices.hpp>

using namespace endo::commands;
using namespace endo::commands::testing;

namespace
{

/// A word as the source writes it.
CommandWord written(std::string_view text)
{
    return { .text = std::string { text } };
}

/// A word that comes from a value.
CommandWord data(std::string_view text)
{
    return { .text = std::string { text }, .origin = WordOrigin::Data };
}

/// The files that a test begins with, each with its name as its content.
void createFiles(Services& services, std::vector<std::string> const& paths)
{
    for (auto const& path: paths)
        REQUIRE(services.files.writeFile(path, path).has_value());
}

/// What is said behind an error if one of the words that are data looks like an option.
std::string noteOn(std::string_view command, std::string_view word)
{
    return std::string { command } + ": '" + std::string { word }
           + "' comes from a value, so it is no option; to pass options, write ...([\"" + std::string { word }
           + "\"])\n";
}

} // namespace

TEST_CASE("data words: rm takes them for names", "[commands]")
{
    auto services = Services {};
    createFiles(services, { "/-rf", "/keep", "/d/file" });
    CHECK(runWords(services, std::vector { written("rm"), data("/-rf") }) == Outcome {});
    CHECK_FALSE(services.files.exists("/-rf"));
    CHECK(services.files.exists("/keep"));

    // `-r` from a value removes no directory.
    createFiles(services, { "/-r" });
    CHECK(runWords(services, std::vector { written("rm"), data("-r"), written("/d") }).exitCode == 1);
    CHECK(services.files.exists("/d/file"));
    CHECK(runWords(services, std::vector { written("rm"), written("-r"), written("/d") }) == Outcome {});
    CHECK_FALSE(services.files.exists("/d/file"));
}

TEST_CASE("data words: a command says why one that looks like an option was none", "[commands]")
{
    auto services = Services {};
    auto const missing = runWords(services, std::vector { written("ls"), data("-l") });
    CHECK(missing.exitCode != 0);
    CHECK(missing.errors.ends_with(noteOn("ls", "-l")));
    // Without an error there is nothing to explain.
    CHECK(runWords(services, std::vector { written("mkdir"), data("--help") }) == Outcome {});
    CHECK(services.files.isDirectory("--help"));
    // A written option is explained by nothing.
    CHECK_FALSE(runWords(services, std::vector { written("rm"), written("-z") }).errors.contains("value"));
}

TEST_CASE("data words: those of `$(...)` are told apart only in what is said", "[commands]")
{
    auto services = Services {};
    createFiles(services, { "/-rf", "/keep" });
    auto const split = [](std::string_view text) {
        return CommandWord { .text = std::string { text }, .origin = WordOrigin::Split };
    };
    CHECK(runWords(services, std::vector { written("rm"), split("/-rf") }) == Outcome {});
    CHECK_FALSE(services.files.exists("/-rf"));
    auto const missing = runWords(services, std::vector { written("ls"), split("-l") });
    CHECK(missing.errors.ends_with(
        "ls: '-l' comes from a value, so it is no option; to pass options from $(\xe2\x80\xa6), write "
        "...(split \" \" $(\xe2\x80\xa6))\n"));
}

TEST_CASE("data words: what is proposed for one can be written in a source", "[commands]")
{
    CHECK(data("--color=always").howToPassAsOption() == R"(...(["--color=always"]))");
    CHECK(data("-\xc3\xa4").howToPassAsOption() == "...([\"-\xc3\xa4\"])");
    // Between quotes these would be another text, or end it.
    for (auto const* const word: { "-a\"b", "-a\\b", "-a\nb", "-a\033[31m", "-a\177" })
    {
        CAPTURE(word);
        CHECK(data(word).howToPassAsOption() == "...([option])");
    }
}

TEST_CASE("data words: `-` is a file, not the standard input", "[commands]")
{
    auto services = Services {};
    REQUIRE(services.files.writeFile("-", "a").has_value());
    CHECK(runWords(services, std::vector { written("cat"), data("-") }, "b") == Outcome { .output = "a" });
    CHECK(runWords(services, std::vector { written("cat"), written("-") }, "b") == Outcome { .output = "b" });
    CHECK(runWords(services, std::vector { written("head"), data("-") }, "b").output.starts_with("a"));
}

TEST_CASE("data words: only a written option counts", "[commands]")
{
    auto services = Services {};
    CHECK(runWords(services, std::vector { written("echo"), data("-n"), data("x") })
          == Outcome { .output = "-n x\n" });
    CHECK(runWords(services, std::vector { written("echo"), written("-n"), data("-e") })
          == Outcome { .output = "-e" });
    CHECK(runWords(services, std::vector { written("echo"), data("--help") })
          == Outcome { .output = "--help\n" });

    REQUIRE(services.files.writeFile("/t", "-v\nx\n").has_value());
    CHECK(runWords(services, std::vector { written("grep"), data("-v"), written("/t") })
          == Outcome { .output = "-v\n" });
    CHECK(runWords(services, std::vector { written("grep"), written("-e"), data("-v"), written("/t") })
          == Outcome { .output = "-v\n" });

    REQUIRE(services.files.writeFile("-3", "1\n2\n3\n").has_value());
    CHECK(runWords(services, std::vector { written("head"), written("-n"), data("2"), data("-3") })
          == Outcome { .output = "1\n2\n" });
}

TEST_CASE("data words: find takes none for a part of its expression", "[commands]")
{
    auto services = Services {};
    createFiles(services, { "-x/-delete" });
    auto const found =
        runWords(services, std::vector { written("find"), data("-x"), written("-name"), data("-delete") });
    CAPTURE(found.output, found.errors);
    // The file system in memory writes the path from its root.
    CHECK(found.exitCode == 0);
    CHECK(found.errors.empty());
    CHECK(found.output.ends_with("-x/-delete\n"));
    CHECK(services.files.exists("-x/-delete"));

    for (auto const* const word: { "-delete", "!", "(" })
    {
        CAPTURE(word);
        auto const refused = runWords(services, std::vector { written("find"), written("."), data(word) });
        CHECK(refused.exitCode == 1);
        CHECK(refused.errors.starts_with(std::string { "find: unexpected argument '" } + word + "'\n"));
    }
    CHECK(services.files.exists("-x/-delete"));
}

TEST_CASE("data words: kill takes no signal and no process group from a value", "[commands]")
{
    auto services = Services {};
    auto const refused = runWords(services, std::vector { written("kill"), data("-9"), data("12") });
    CHECK(refused.exitCode == 1);
    CHECK(refused.errors.starts_with("kill: '-9' is no process\n"));
    // Whoever wrote this meant another signal, so the other operand gets none either.
    CHECK(services.processes.sentSignals().empty());

    CHECK(runWords(services, std::vector { written("kill"), written("-s"), data("KILL"), data("13") })
          == Outcome {});
    REQUIRE(services.processes.sentSignals().size() == 1);
    CHECK(services.processes.sentSignals().back().first == 13);
    CHECK(services.processes.sentSignals().back().second == 9);
}

TEST_CASE("kill: sends nothing if one of its words is wrong", "[commands]")
{
    struct Row
    {
        CommandWord wrong;
        std::string_view message;
    };

    for (auto const& [wrong, message]: {
             Row { .wrong = data("-9"), .message = "kill: '-9' is no process\n" },
             Row { .wrong = written("abc"), .message = "kill: abc: invalid process id\n" },
             Row { .wrong = data(""), .message = "kill: : invalid process id\n" },
             Row { .wrong = written("%x"), .message = "kill: %x: invalid job specification\n" },
             Row { .wrong = data("%0"), .message = "kill: %0: invalid job specification\n" },
         })
    {
        CAPTURE(wrong.text);
        auto services = Services {};
        // Also behind an operand that is right.
        auto const outcome = runWords(services, std::vector { written("kill"), written("12"), wrong });
        CHECK(outcome.exitCode == 1);
        CHECK(outcome.errors.starts_with(message));
        CHECK(services.processes.sentSignals().empty());
    }

    // Each wrong word is named.
    auto services = Services {};
    CHECK(
        runWords(services, std::vector { written("kill"), written("a"), written("12"), written("b") })
        == Outcome { .exitCode = 1, .errors = "kill: a: invalid process id\nkill: b: invalid process id\n" });
    CHECK(services.processes.sentSignals().empty());
}

TEST_CASE("data words: cd takes `-` for a directory", "[commands]")
{
    auto services = Services {};
    REQUIRE(services.environment.set("OLDPWD", "/old").has_value());
    CHECK(runWords(services, std::vector { written("cd"), data("-") }) == Outcome {});
    CHECK(services.environment.get("PWD").value_or("").ends_with("-"));
}

TEST_CASE("data words: what a program of the system would read as syntax is not passed to it", "[commands]")
{
    struct Row
    {
        std::string_view command;
        std::string_view option; ///< A written word that hands the command over to the system.
        std::string_view value;  ///< A word from a value, behind it.
        bool isRefused = false;
    };

    for (auto const& [command, option, value, isRefused]: {
             Row { .command = "grep", .option = "-P", .value = "-r", .isRefused = true },
             Row { .command = "grep", .option = "-P", .value = "-", .isRefused = true },
             // Also behind an option that takes a value: the options of the program are not known.
             Row { .command = "grep", .option = "-Pm", .value = "-1", .isRefused = true },
             Row { .command = "grep", .option = "-P", .value = "a+" },
             Row { .command = "grep", .option = "-P", .value = "+1" },
             Row { .command = "grep", .option = "-P", .value = "!" },
             Row { .command = "head", .option = "-q", .value = "+3", .isRefused = true },
             Row { .command = "tail", .option = "-q", .value = "+3", .isRefused = true },
             Row { .command = "sort", .option = "-g", .value = "+1", .isRefused = true },
             Row { .command = "sort", .option = "-g", .value = "a+" },
             Row { .command = "find", .option = "-exec", .value = "!", .isRefused = true },
             Row { .command = "find", .option = "-exec", .value = "(", .isRefused = true },
             Row { .command = "find", .option = "-exec", .value = ")", .isRefused = true },
             Row { .command = "find", .option = "-exec", .value = ",", .isRefused = true },
             Row { .command = "find", .option = "-exec", .value = "a!" },
             Row { .command = "ps", .option = "-f", .value = "aux", .isRefused = true },
         })
    {
        CAPTURE(command, option, value);
        auto const& row = *findCommand(command);
        auto const words = std::vector { written(option), data(value) };
        CHECK(wantsSystemProgram(row, words));
        CHECK(findWordNotPassedOn(row, words).has_value() == isRefused);
        // The same text as a written word is for the program to judge.
        CHECK_FALSE(findWordNotPassedOn(row, std::vector { written(option), written(value) }));
    }
    // A word from a value does not hand a command over by looking like an option of it.
    CHECK_FALSE(wantsSystemProgram(*findCommand("grep"), std::vector { data("-P"), written("file") }));
    CHECK_FALSE(wantsSystemProgram(*findCommand("find"), std::vector { written("."), data("-delete") }));
    CHECK_FALSE(wantsSystemProgram(*findCommand("ls"), std::vector { data("-l") }));
}

TEST_CASE("data words: a command in a job learns from the option where they are", "[commands]")
{
    auto const split = CommandWord { .text = "-l", .origin = WordOrigin::Split };
    CHECK(builtinOption(std::vector { written("-r"), written("f") }) == "--builtin");
    CHECK(builtinOption(std::vector { data("-rf"), written("-r"), split }) == "--builtin=1,3s");

    auto const run = [](std::vector<char const*> const& arguments) {
        return runBuiltinProcess(arguments);
    };
    // As written words these two would ask for help, and end with 0.
    CHECK(run({ "--builtin=1", "sleep", "--help" }) != 0);
    CHECK(run({ "--builtin=1s", "sleep", "--help" }) != 0);
    // Nothing runs if not all of the list names an argument.
    for (auto const* const option:
         { "--builtin=", "--builtin=0", "--builtin=2", "--builtin=1,x", "--builtin=1," })
    {
        CAPTURE(option);
        CHECK(run({ option, "sleep", "0" }) == 126);
    }
    CHECK(run({ "--builtins", "sleep", "0" }) == std::nullopt);
}

TEST_CASE("data words: the date of the system gets one only as the value of an option", "[commands]")
{
    auto const* const date = findCommand("date");
    REQUIRE(date != nullptr);
    auto const refused = [&](std::vector<CommandWord> const& words) -> std::string {
        auto const found = findWordNotPassedOn(*date, words);
        return found ? std::format("{}: {}", found->word->text, found->would) : std::string {};
    };
    constexpr auto Clock = ": set the clock with it";
    // Each is handed over, for the option that only the system's date has.
    CHECK(refused({ written("-R"), data("123") }) == std::string { "123" } + Clock);
    CHECK(refused({ data("123"), written("-R") }) == std::string { "123" } + Clock);
    CHECK(refused({ written("-u"), data("123") }) == std::string { "123" } + Clock);
    CHECK(refused({ written("-R"), written("--"), data("123") }) == std::string { "123" } + Clock);
    CHECK(refused({ written("-d"), data("x"), data("123") }) == std::string { "123" } + Clock);
    // Whether an option of the system takes a value is not known.
    CHECK(refused({ written("-r"), data("file") }) == std::string { "file" } + Clock);
    CHECK(refused({ written("-R"), written("-d"), data("yesterday") }).empty());
    CHECK(refused({ written("--date"), data("x"), written("-R") }).empty());
    CHECK(refused({ written("-R"), written("123") }).empty());
    CHECK(refused({ written("-d"), data("-5") }) == "-5: ");
}

TEST_CASE("data words: no parser looks for itself whether a text begins with `-`", "[commands]")
{
    // A parser asks CommandWord::isOption(). These lines look at a text that is not an argument as a whole.
    auto const exceptions = std::map<std::string, int> {
        { "CommandWord.hpp", 2 },     // the rule itself
        { "InlineArgParser.cpp", 2 }, // a line count, and what a message calls a word
        { "Patterns.cpp", 1 },        // a match of a pattern gets `./`
        { "Processes.cpp", 1 },       // `kill` refuses a data target that looks like a signal
        { "Table.cpp", 1 },           // the note
    };
    auto found = std::map<std::string, int> {};
    for (auto const& entry: std::filesystem::directory_iterator(ENDO_COMMANDS_SOURCES))
    {
        auto const name = entry.path().filename().string();
        if ((!name.ends_with(".cpp") && !name.ends_with(".hpp")) || name.ends_with("_test.cpp"))
            continue;
        auto file = std::ifstream { entry.path() };
        for (auto line = std::string {}; std::getline(file, line);)
            if (line.contains("starts_with('-')"))
                ++found[name];
    }
    CHECK(found == exceptions);
}
