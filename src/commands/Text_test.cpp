// SPDX-License-Identifier: Apache-2.0
#include <core/platform/NativeFileSystem.hpp>
#include <core/platform/PathUtils.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <initializer_list>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>

#include <fcntl.h>

#include <commands/TestServices.hpp>

using namespace endo::commands;
using namespace endo::commands::testing;
using endo::platform::WriteResult;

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
    // Each line would take twice as long as this if a reader slept for 100 ms before each block.
    constexpr auto TimeLimit = std::chrono::milliseconds { 50 };
    constexpr auto Lines = 50;

    for (auto const& arguments: std::initializer_list<Arguments> {
             { "cut", "-f", "1" },
             { "uniq" },
             { "tr", "a", "b" },
             { "cat", "-E" },
             { "grep", "[0-9]" },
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
        // A busy machine can hold some lines up, but not most of them.
        auto quick = 0;
        for (auto const number: std::views::iota(0, Lines))
        {
            auto const start = std::chrono::steady_clock::now();
            auto const line = std::to_string(number);
            CHECK(endo::platform::writeAll(input->writer(), line + "\n") == WriteResult::Complete);
            CHECK(readSome(*output).starts_with(line));
            quick += std::chrono::steady_clock::now() - start < TimeLimit ? 1 : 0;
        }
        CHECK(quick > Lines / 2);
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
             { "clip" },
             { "grep", "x" },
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

    // Every file that cannot be read is reported, also behind the last line that is wanted, and there is no
    // output.
    REQUIRE(services.files.writeFile("/locked", "x").has_value());
    services.files.denyAccess("/locked");
    auto const missing = runWith(services, { "head", "-n", "1", "/one", "/none", "/locked" });
    CHECK(missing.exitCode == 1);
    CHECK(missing.output.empty());
    CHECK(missing.errors.starts_with("head: /none: "));
    CHECK(missing.errors.contains("\nhead: /locked: "));

    auto const cat = runWith(services, { "cat", "/none", "/two" });
    CHECK(cat
          == Outcome {
              .exitCode = 1, .output = "b\nc\n", .errors = "cat: /none: No such file or directory\n" });
}

TEST_CASE("Commands read their own output file only once", "[commands]")
{
    auto const directory = core::testing::ScopedTempDir { "endo-commands" };
    auto const path = directory.path() / "file";
    auto const name = path.string();
    auto& files = core::platform::NativeFileSystem::instance();
    auto& processes = nativeProcesses();

    for (auto const& arguments: std::initializer_list<Arguments> {
             { "cat", name },
             { "uniq", name },
             { "grep", ".", name },
             { "tr", "x", "y" },
             { "cat", "-E" },
         })
    {
        CAPTURE(arguments);
        REQUIRE(files.writeFile(path, "a\nb\n").has_value());
        auto const input = processes.openFile(path, O_RDONLY);
        auto const output = processes.openFile(path, O_WRONLY | O_APPEND);
        REQUIRE(input.has_value());
        REQUIRE(output.has_value());

        auto services = Services {};
        services.fileSystem = &files;
        // Without the limit, each round adds a few bytes and the command never ends.
        auto rounds = 0;
        services.stop = [&rounds] {
            return ++rounds > 100;
        };
        CHECK(services.run(arguments, *input, *output, core::platform::standardError()).first == 0);
        processes.closeHandle(*input);
        processes.closeHandle(*output);
        CHECK(files.readFile(path) == (arguments.back() == "-E" ? "a\nb\na$\nb$\n" : "a\nb\na\nb\n"));
    }
}

TEST_CASE("cat ends with the last line of a range", "[commands]")
{
    auto const input = newPipe();
    auto const output = newPipe();
    REQUIRE(endo::platform::writeAll(input->writer(), "a\nb\n") == WriteResult::Complete);
    auto services = Services {};
    // It would wait for a third line.
    auto asked = 0;
    services.stop = [&asked] {
        return ++asked > 3;
    };
    CHECK(
        services
            .run({ "cat", "-r", "1..2" }, input->reader(), output->writer(), core::platform::standardError())
            .first
        == 0);
    output->closeWriter();
    CHECK(readAll(*output) == "a\nb\n");
}

TEST_CASE("The null device is empty input", "[commands]")
{
    auto& processes = nativeProcesses();
    auto const input = processes.openFile(core::platform::resolveDevicePath("/dev/null"), O_RDONLY);
    REQUIRE(input.has_value());
    auto const output = newPipe();
    auto services = Services {};
    CHECK(services.run({ "cat" }, *input, output->writer(), core::platform::standardError()).first == 0);
    processes.closeHandle(*input);
    output->closeWriter();
    CHECK(readAll(*output).empty());
}

TEST_CASE("grep tells about a read error", "[commands]")
{
    auto const directory = core::testing::ScopedTempDir { "endo-commands" };
    auto& processes = nativeProcesses();
    // Open only for writing, so it cannot be read.
    auto const input = processes.openFile(directory.path() / "file", O_WRONLY | O_CREAT);
    REQUIRE(input.has_value());
    auto const errors = newPipe();
    auto services = Services {};
    CHECK(services.run({ "grep", "x" }, *input, core::platform::standardOutput(), errors->writer()).first
          == 2);
    processes.closeHandle(*input);
    errors->closeWriter();
    CHECK(readAll(*errors) == "grep: (standard input): read error\n");
}

#if !defined(_WIN32) // There, writing cannot be stopped.
TEST_CASE("Writing to a full pipe can be stopped", "[commands]")
{
    auto services = Services {};
    services.stop = [] {
        return true;
    };
    auto const output = newPipe(); // Nobody reads.
    CHECK(services.run({ "echo", std::string(1'000'000, 'x') },
                       core::platform::InvalidHandle,
                       output->writer(),
                       core::platform::standardError())
          == std::pair { 130, WriteResult::Stopped });
}
#endif

TEST_CASE("echo joins its arguments and knows escapes", "[commands]")
{
    auto services = Services {};

    struct Row
    {
        Arguments arguments;
        std::string_view output;
    };

    for (auto const& [arguments, output]: std::initializer_list<Row> {
             { .arguments = { "echo" }, .output = "\n" },
             { .arguments = { "echo", "hello" }, .output = "hello\n" },
             { .arguments = { "echo", "hello", "world" }, .output = "hello world\n" },
             { .arguments = { "echo", "-e", R"(a\tb\tc)" }, .output = "a\tb\tc\n" },
             { .arguments = { "echo", "-e", R"(a\nb)" }, .output = "a\nb\n" },
             { .arguments = { "echo", "-ne", R"(a\tb)" }, .output = "a\tb" },
             { .arguments = { "echo", "-en", R"(a\nb)" }, .output = "a\nb" },
         })
    {
        CAPTURE(arguments);
        CHECK(runWith(services, arguments) == Outcome { .output = std::string { output } });
    }
}

TEST_CASE("cat shows parts of its input", "[commands]")
{
    auto services = Services {};

    struct Row
    {
        Arguments arguments;
        std::string_view input;
        std::string_view output;
    };

    for (auto const& [arguments, input, output]: std::initializer_list<Row> {
             { .arguments = { "cat", "-A" }, .input = "a\tb\n", .output = "a^Ib$\n" },
             { .arguments = { "cat", "--range", "2..4" }, .input = "a\nb\nc\nd\ne\n", .output = "b\nc\nd\n" },
             { .arguments = { "cat", "--range=2..3" }, .input = "a\nb\nc\nd\n", .output = "b\nc\n" },
             { .arguments = { "cat", "--range", "2..2" }, .input = "a\nb\nc\n", .output = "b\n" },
             { .arguments = { "cat", "-r", "3.." }, .input = "a\nb\nc\nd\ne\n", .output = "c\nd\ne\n" },
             { .arguments = { "cat", "-r", "..2" }, .input = "a\nb\nc\nd\ne\n", .output = "a\nb\n" },
             { .arguments = { "cat", "-sr", "1..6" }, .input = "a\n\n\n\nb\nc\n", .output = "a\n\nb\nc\n" },
         })
    {
        CAPTURE(arguments);
        CHECK(runWith(services, arguments, input) == Outcome { .output = std::string { output } });
    }

    for (auto const& arguments: std::initializer_list<Arguments> {
             { "cat", "--range", ".." },
             { "cat", "--range", "5..2" },
             { "cat", "--range", "abc..5" },
             { "cat", "-r" },
             { "cat", "--indent", "abc" },
             { "cat", "--indent", "-1" },
             { "cat", "--indent" },
         })
    {
        CAPTURE(arguments);
        auto const refused = runWith(services, arguments, "a\n");
        CHECK(refused.exitCode == 1);
        CHECK(refused.output.empty());
        CHECK(refused.errors.starts_with("cat: "));
    }
}

TEST_CASE("cat passes on the bytes of a file that no terminal shows", "[commands]")
{
    auto services = Services {};
    auto const image = std::string { "P6\n1 1\n255\n" };
    auto const binary = std::string("hello\0world", 11);
    auto const markdown = std::string { "# Title\n\n[Docs](https://endo-lang.org/)\n" };
    REQUIRE(services.files.writeFile("/raw.ppm", image).has_value());
    REQUIRE(services.files.writeFile("/binary.dat", binary).has_value());
    REQUIRE(services.files.writeFile("/page.md", markdown).has_value());

    CHECK(runWith(services, { "cat", "--raw", "/raw.ppm" }) == Outcome { .output = image });
    CHECK(runWith(services, { "cat", "--raw", "/binary.dat" }) == Outcome { .output = binary });
    CHECK(runWith(services, { "cat", "/page.md" }) == Outcome { .output = markdown });
    CHECK(runWith(services, { "cat", "--raw", "/page.md" }) == Outcome { .output = markdown });
    CHECK(runWith(services, { "cat", "--raw", "--indent", "5", "/page.md" })
          == Outcome { .output = markdown });
    auto const numbered = runWith(services, { "cat", "-n", "/page.md" });
    CHECK(numbered.output.contains("1\t# Title"));
    CHECK_FALSE(numbered.output.contains("\033]8;;"));
}

TEST_CASE("cat follows links and says why it cannot read", "[commands]")
{
    auto services = Services {};
    REQUIRE(services.files.writeFile("/target.txt", "through the link\n").has_value());
    REQUIRE(services.files.writeFile("/locked.txt", "secret\n").has_value());
    REQUIRE(services.files.createDirectory("/adir").has_value());
    services.files.addSymlink("/link.txt", "/target.txt");
    services.files.denyAccess("/locked.txt");

    CHECK(runWith(services, { "cat", "/link.txt" }) == Outcome { .output = "through the link\n" });
    CHECK(runWith(services, { "cat", "/adir" }).errors.contains("Is a directory"));
    CHECK(runWith(services, { "cat", "/locked.txt" }).errors.contains("Permission denied"));
}

TEST_CASE("cat lists its options", "[commands]")
{
    auto services = Services {};
    for (auto const* const flag: { "--help", "-h" })
    {
        CAPTURE(flag);
        auto const help = runWith(services, { "cat", flag });
        CHECK(help.exitCode == 0);
        for (auto const* const option: { "# cat", "--number", "--range", "--columns", "--rows", "--raw" })
            CHECK(help.output.contains(option));
    }
}

TEST_CASE("grep's exit codes and file selection", "[commands]")
{
    auto services = Services {};
    REQUIRE(services.files.writeFile("/d/a.txt", "hello from a\n").has_value());
    REQUIRE(services.files.writeFile("/d/b.cpp", "hello from b\n").has_value());
    REQUIRE(services.files.writeFile("/d/other", "world\n").has_value());
    REQUIRE(services.files.writeFile("/d/build/out.txt", "hello from build\n").has_value());

    CHECK(runWith(services, { "grep", "-q", "hello" }, "hello\n") == Outcome {});
    CHECK(runWith(services, { "grep", "-q", "xyz" }, "hello\n") == Outcome { .exitCode = 1 });
    CHECK(runWith(services, { "grep", "xyz", "/d/a.txt" }) == Outcome { .exitCode = 1 });
    CHECK(runWith(services, { "grep", "-H", "hello", "/d/a.txt" }).output == "/d/a.txt:hello from a\n");
    CHECK(runWith(services, { "grep", "-h", "hello", "/d/a.txt", "/d/b.cpp" }).output
          == "hello from a\nhello from b\n");

    auto const without = runWith(services, { "grep", "-L", "hello", "/d/a.txt", "/d/other" });
    CHECK_FALSE(without.output.contains("a.txt"));
    CHECK(without.output.contains("other"));

    auto const included = runWith(services, { "grep", "-r", "--include=*.txt", "hello", "/d" });
    CHECK(included.output.contains("a.txt"));
    CHECK_FALSE(included.output.contains("b.cpp"));

    auto const excluded = runWith(services, { "grep", "-rH", "--exclude-dir=build", "hello", "/d" });
    CHECK(excluded.output.contains("a.txt"));
    CHECK_FALSE(excluded.output.contains("out.txt"));

    auto const missing = runWith(services, { "grep", "hello", "/none" });
    CHECK(missing.exitCode == 2);
    services.files.denyAccess("/d/a.txt");
    for (auto const* const flag: { "-n", "-I" })
    {
        CAPTURE(flag);
        auto const locked = runWith(services, { "grep", flag, "hello", "/d/a.txt" });
        CHECK(locked.exitCode == 2);
        CHECK(locked.errors.contains("Permission denied"));
    }

    auto const help = runWith(services, { "grep", "--help" });
    CHECK(help.exitCode == 0);
    CHECK(help.output.contains("Usage"));
}

TEST_CASE("clip refuses more than it can copy", "[commands]")
{
    auto services = Services {};
    auto const source = newPipe();
    auto const errors = newPipe();
    {
        auto const feeder = std::jthread { [&source] {
            auto const block = std::string(65536, 'y');
            while (endo::platform::writeAll(source->writer(), block) == WriteResult::Complete)
            {
            }
        } };
        CHECK(services.run({ "clip" }, source->reader(), core::platform::standardOutput(), errors->writer())
                  .first
              == 1);
        source->closeReader();
    }
    errors->closeWriter();
    CHECK(readAll(*errors).contains("too large"));
}
