// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string>
#include <string_view>

#include <platform/windows/CommandLine.hpp>

using namespace endo::platform;
using namespace std::string_literals;
using namespace std::string_view_literals;

TEST_CASE("CommandLine.isBatchFile", "[platform]")
{
    CHECK(isBatchFile("C:\\tools\\npm.CMD"));
    CHECK(isBatchFile("run.bat. ."));
    CHECK_FALSE(isBatchFile("run.exe"));
    CHECK_FALSE(isBatchFile("bat"));
}

TEST_CASE("CommandLine.program", "[platform]")
{
    auto const line = buildCommandLine("a b.exe", std::array { "x&calc"s, "%PATH%"s, "c \"d\\"s });
    REQUIRE(line.has_value());
    CHECK(line->reader == CommandLineReader::Program);
    CHECK(line->text == R"("a b.exe" x&calc %PATH% "c \"d\\")");
}

TEST_CASE("CommandLine.batchFile", "[platform]")
{
    struct Row
    {
        std::string argument;
        std::string_view expected;
    };

    constexpr auto Start = R"(cmd.exe /e:ON /v:OFF /d /c ""C:\npm.cmd" )"sv;
    for (auto const& [argument, expected]: {
             Row { .argument = "install", .expected = "install" },
             Row { .argument = "", .expected = R"("")" },
             Row { .argument = "a b", .expected = R"("a b")" },
             Row { .argument = "x&calc", .expected = R"("x&calc")" },
             Row { .argument = "x\"&calc", .expected = R"("x""&calc")" },
             Row { .argument = "a\\\"", .expected = R"("a\\""")" },
             Row { .argument = "%PATH%", .expected = R"("%%cd:~,%PATH%%cd:~,%")" },
             Row { .argument = "dir\\", .expected = R"("dir\\")" },
         })
    {
        INFO(argument);
        auto const line = buildCommandLine("C:/npm.cmd", std::array { argument });
        REQUIRE(line.has_value());
        CHECK(line->reader == CommandLineReader::CommandProcessor);
        CHECK(line->text == std::string { Start } + std::string { expected } + "\"");
    }
}

TEST_CASE("CommandLine.refuses_what_cannot_be_passed", "[platform]")
{
    CHECK_FALSE(buildCommandLine("npm.cmd", std::array { "a\nb"s }).has_value());
    CHECK_FALSE(buildCommandLine("npm.cmd", std::array { "a\rb"s }).has_value());
    CHECK_FALSE(buildCommandLine("npm.cmd", std::array { "a\0b"s }).has_value());
    CHECK_FALSE(buildCommandLine("npm.exe", std::array { "a\0b"s }).has_value());
    CHECK(buildCommandLine("npm.exe", std::array { "a\nb"s }).has_value());
}
