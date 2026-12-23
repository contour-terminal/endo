// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <initializer_list>
#include <string>
#include <string_view>

#include <commands/TestServices.hpp>

using namespace endo::commands;
using namespace endo::commands::testing;

TEST_CASE("System commands", "[commands]")
{
    auto services = Services {};

    struct Row
    {
        Arguments arguments;
        std::string_view output;
    };

    for (auto const& [arguments, output]: std::initializer_list<Row> {
             { .arguments = { "date", "+%F %T" }, .output = "2026-04-16 00:30:00\n" },
             { .arguments = { "date", "-u", "-f", "%F %T" }, .output = "2026-04-15 23:30:00\n" },
             { .arguments = { "date", "--epoch" }, .output = "1776295800\n" },
             { .arguments = { "date", "-u", "--epoch", "-d", "@0" }, .output = "Thu Jan  1 00:00:00 " },
             { .arguments = { "cal", "2", "2026" },
               .output = "   February 2026    \n"
                         "Mo Tu We Th Fr Sa Su\n"
                         "                   1\n"
                         " 2  3  4  5  6  7  8\n"
                         " 9 10 11 12 13 14 15\n"
                         "16 17 18 19 20 21 22\n"
                         "23 24 25 26 27 28   \n"
                         "                    \n" },
             { .arguments = { "uname", "-mn" }, .output = "node machine\n" },
             { .arguments = { "uname" }, .output = "System\n" },
             { .arguments = { "nproc", "--ignore=3" }, .output = "1\n" },
             { .arguments = { "whoami" }, .output = "user\n" },
             { .arguments = { "pwd" }, .output = "/home/testuser\n" },
             { .arguments = { "sleep", "0.001s", "0" }, .output = "" },
         })
    {
        CAPTURE(arguments);
        CHECK(runWith(services, arguments).output.starts_with(output));
    }

    services.stop = [] {
        return true;
    };
    CHECK(runWith(services, { "sleep", "1d" }).exitCode == 130);
}
