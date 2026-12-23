// SPDX-License-Identifier: Apache-2.0
#include <core/platform/Clock.hpp>
#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestWorkingDirectory.hpp>
#include <core/testing/Environment.hpp>
#include <core/tui/ClipboardWriter.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <commands/Table.hpp>
#include <platform/Pipe.hpp>
#include <platform/Streams.hpp>
#include <platform/testing/MockProcessManager.hpp>
#include <platform/testing/MockProcessProvider.hpp>

#if !defined(_WIN32)
    #include <csignal>
#endif

using namespace endo::commands;
using endo::platform::InputState;
using endo::platform::Pipe;
using endo::platform::WriteResult;

namespace
{

using Arguments = std::vector<std::string>;

std::unique_ptr<Pipe> newPipe()
{
    auto pipe = endo::platform::createPipe();
    REQUIRE(pipe.has_value());
    return std::move(*pipe);
}

/// Reads what is in a pipe, or waits up to ten seconds for something to arrive.
std::string readSome(Pipe const& pipe)
{
    if (endo::platform::waitForInput(pipe.reader(), std::chrono::seconds { 10 }) != InputState::Ready)
        return "(nothing arrived)";
    auto buffer = std::array<char, 4096> {};
    auto const count = core::platform::platformRead(pipe.reader(), buffer.data(), buffer.size());
    return { buffer.data(), static_cast<std::size_t>(std::max<std::intptr_t>(count, 0)) };
}

/// Reads a pipe to its end.
std::string readAll(Pipe const& pipe)
{
    auto result = std::string {};
    while (true)
    {
        auto const next = readSome(pipe);
        if (next.empty())
            return result;
        result += next;
    }
}

/// Everything commands share. Two commands may use it at the same time.
class Services
{
  public:
    Services()
    {
#if !defined(_WIN32)
        // As a process that runs pipelines has to: writing to a closed pipe is an error then, not the end.
        std::signal(SIGPIPE, SIG_IGN);
#endif
    }

    /// Runs a command.
    /// @return Its exit code, and what its last write ended with.
    std::pair<int, WriteResult> run(Arguments const& arguments,
                                    core::platform::NativeHandle input,
                                    core::platform::NativeHandle output,
                                    core::platform::NativeHandle errors)
    {
        auto const* const command = findCommand(arguments.front());
        if (command == nullptr)
            return { -1, WriteResult::Failed };
        auto context = Context { .files = files,
                                 .workingDirectory = _workingDirectory,
                                 .environment = _environment,
                                 .variables = _variables,
                                 .processes = _processes,
                                 .processList = _processList,
                                 .highlighters = _highlighters,
                                 .clipboard = _clipboard,
                                 .input = input,
                                 .output = output,
                                 .errors = errors,
                                 .stop = stop };
        auto const exitCode = command->run(context, arguments);
        return { exitCode, context.written };
    }

    core::platform::testing::InMemoryFileSystem files;
    std::function<bool()> stop = [] {
        return false;
    };

  private:
    core::platform::testing::TestWorkingDirectory _workingDirectory;
    core::testing::FakeEnvironment _environment;
    endo::platform::EnvironmentOverlay _variables;
    endo::platform::testing::MockProcessManager _processes;
    endo::platform::testing::MockProcessProvider _processList;
    core::tui::SyntaxHighlighterRegistry _highlighters;
    core::tui::ClipboardWriter _clipboard { [] -> core::tui::TerminalChannelResult {
                                               return std::unexpected(
                                                   core::tui::TerminalChannelError::NoTerminal);
                                           },
                                            core::platform::defaultSteadyClock() };
};

/// What a command that got all of its input at once did.
struct Outcome
{
    int exitCode = 0;
    std::string output;
    std::string errors;

    bool operator==(Outcome const&) const = default;
};

Outcome runWith(Services& services, Arguments const& arguments, std::string_view inputText = {})
{
    auto const input = newPipe();
    auto const output = newPipe();
    auto const errors = newPipe();
    REQUIRE(endo::platform::writeAll(input->writer(), inputText) == WriteResult::Complete);
    input->closeWriter();
    auto const exitCode = services.run(arguments, input->reader(), output->writer(), errors->writer()).first;
    output->closeWriter();
    errors->closeWriter();
    return { .exitCode = exitCode, .output = readAll(*output), .errors = readAll(*errors) };
}

} // namespace

TEST_CASE("An endless command ends once head has its lines", "[commands]")
{
    auto services = Services {};
    auto const source = newPipe();
    auto const middle = newPipe();
    auto const result = newPipe();
    auto catEnded = std::pair { -1, WriteResult::Complete };
    {
        auto const feeder = std::jthread { [&source] {
            while (endo::platform::writeAll(source->writer(), "y\n") == WriteResult::Complete)
            {
            }
        } };
        auto const cat = std::jthread { [&] {
            catEnded =
                services.run({ "cat" }, source->reader(), middle->writer(), core::platform::standardError());
            source->closeReader();
        } };
        CHECK(services
                  .run({ "head", "-n", "5" },
                       middle->reader(),
                       result->writer(),
                       core::platform::standardError())
                  .first
              == 0);
        middle->closeReader();
    }
    result->closeWriter();
    CHECK(readAll(*result) == "y\ny\ny\ny\ny\n");
    CHECK(catEnded == std::pair { 0, WriteResult::Closed });
}

TEST_CASE("Filters give out each line before their input ends", "[commands]")
{
    // Twice the time that all lines may take would pass if a reader slept for 100 ms before each block.
    constexpr auto Lines = 50;
    constexpr auto TimeLimit = std::chrono::milliseconds { Lines * 100 / 2 };

    for (auto const& arguments: std::initializer_list<Arguments> {
             { "cut", "-f", "1" },
             { "uniq" },
             { "tr", "a", "b" },
             { "cat", "-E" },
             { "tee" },
         })
    {
        CAPTURE(arguments);
        auto services = Services {};
        auto const input = newPipe();
        auto const output = newPipe();
        auto const command = std::jthread { [&] {
            std::ignore =
                services.run(arguments, input->reader(), output->writer(), core::platform::standardError());
        } };
        auto const start = std::chrono::steady_clock::now();
        for (auto const number: std::views::iota(0, Lines))
        {
            auto const line = std::to_string(number);
            CHECK(endo::platform::writeAll(input->writer(), line + "\n") == WriteResult::Complete);
            CHECK(readSome(*output).starts_with(line));
        }
        CHECK(std::chrono::steady_clock::now() - start < TimeLimit);
        input->closeWriter();
    }
}

TEST_CASE("Commands that read end with 130 when asked to", "[commands]")
{
    auto services = Services {};
    services.stop = [] {
        return true;
    };
    for (auto const& arguments: std::initializer_list<Arguments> {
             { "cat" },
             { "cut", "-f", "1" },
             { "head" },
             { "sort" },
             { "tail" },
             { "tail", "-f" },
             { "tee" },
             { "tr", "a", "b" },
             { "uniq" },
             { "wc" },
         })
    {
        CAPTURE(arguments);
        CHECK(runWith(services, arguments, "text\n") == Outcome { .exitCode = 130 });
    }
}

TEST_CASE("The text commands", "[commands]")
{
    auto services = Services {};
    REQUIRE(services.files.writeFile("/one", "a\nb").has_value());
    REQUIRE(services.files.writeFile("/two", "b\nc\n").has_value());
    REQUIRE(services.files.writeFile("/w/-n", "dash\n").has_value());

    struct Row
    {
        Arguments arguments;
        std::string_view input;
        std::string_view output;
    };

    for (auto const& [arguments, input, output]: std::initializer_list<Row> {
             { .arguments = { "basename", "--", "-h" }, .input = "", .output = "-h\n" },
             { .arguments = { "basename", "/x/a.txt", ".txt" }, .input = "", .output = "a\n" },
             { .arguments = { "dirname", "--", "-h/x" }, .input = "", .output = "-h\n" },
             { .arguments = { "echo", "-n", "--", "-e" }, .input = "", .output = "-e" },
             { .arguments = { "echo", "-nx", "a", "--", "b" }, .input = "", .output = "-nx a -- b" },
             { .arguments = { "echo", "-e", R"(\0101\x42\x4\q\xg\\n\)" },
               .input = "",
               .output = "AB\x04\\q\\xg\\n\\\n" },
             { .arguments = { "cat", "/one", "/two" }, .input = "", .output = "a\nbb\nc\n" },
             { .arguments = { "cat", "--", "/w/-n" }, .input = "", .output = "dash\n" },
             { .arguments = { "cat", "-nE", "/one", "-" },
               .input = "\tx\n",
               .output = "     1\ta$\n     2\tb     3\t\tx$\n" },
             { .arguments = { "cat", "-bsT" },
               .input = "\n\na\t\n\nb",
               .output = "\n     1\ta^I\n\n     2\tb" },
             { .arguments = { "cat", "-nr", "2..3" },
               .input = "a\nb\nc\nd\n",
               .output = "     2\tb\n     3\tc\n" },
             { .arguments = { "head", "-n", "3", "--", "/one", "/two" }, .input = "", .output = "a\nb\nb\n" },
             { .arguments = { "head", "-n", "0" }, .input = "a\n", .output = "" },
             { .arguments = { "tail", "-n", "2" }, .input = "a\nb\r\nc", .output = "b\nc\n" },
             { .arguments = { "tail", "-n", "1", "-f" }, .input = "a\nb\n", .output = "b\n" },
             { .arguments = { "wc" }, .input = "a b\r\n c\n", .output = "2 3 7\n" },
             { .arguments = { "wc", "-lc", "--", "/one", "-" }, .input = "x\n", .output = "3 6\n" },
             { .arguments = { "sort", "-rnk", "2" }, .input = "a 9\nb 10\n", .output = "b 10\na 9\n" },
             { .arguments = { "sort", "-u", "--", "/one", "/two" }, .input = "", .output = "a\nb\nc\n" },
             { .arguments = { "uniq", "-ci" }, .input = "a\nA\nb\n", .output = "      2 a\n      1 b\n" },
             { .arguments = { "uniq", "-d", "--" }, .input = "a\nb\nb\nb\n", .output = "b\n" },
             { .arguments = { "cut", "-d", ",", "-f", "3-,1" }, .input = "a,b,c,d\n", .output = "c,d,a\n" },
             { .arguments = { "cut", "-c", "-2,0,4", "--" }, .input = "abcd\n", .output = "abd\n" },
             { .arguments = { "tr", "--", "-a", "+b" }, .input = "-a-", .output = "+b+" },
             { .arguments = { "tr", "-s", "a-c", "x" }, .input = "abcdd", .output = "xdd" },
             { .arguments = { "tr", "-d", "c-a" }, .input = "abcd\n", .output = "d\n" },
             { .arguments = { "tee", "--", "/copy" }, .input = "text", .output = "text" },
             { .arguments = { "tee", "-a", "/copy" }, .input = "+", .output = "+" },
         })
    {
        CAPTURE(arguments);
        CHECK(runWith(services, arguments, input) == Outcome { .output = std::string { output } });
    }
    CHECK(services.files.readFile("/copy") == "text+");

    // Every missing file is reported, and there is no output.
    auto const missing = runWith(services, { "head", "/one", "/none", "/two", "/nor-this" });
    CHECK(missing.exitCode == 1);
    CHECK(missing.output.empty());
    CHECK(missing.errors.starts_with("head: /none: "));
    CHECK(missing.errors.contains("\nhead: /nor-this: "));

    auto const cat = runWith(services, { "cat", "/none", "/two" });
    CHECK(cat
          == Outcome {
              .exitCode = 1, .output = "b\nc\n", .errors = "cat: /none: No such file or directory\n" });
}
