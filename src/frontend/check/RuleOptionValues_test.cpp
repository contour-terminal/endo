// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>

#include <array>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/Rules.hpp>
#include <frontend/check/TestInference.hpp>

using namespace endo::frontend;
using namespace endo::frontend::testing;

namespace
{

/// @return What the rules report for a source that has no errors before them.
[[nodiscard]] std::string reported(std::string_view source)
{
    auto names = resolvedWith(source, {}, endo::typedtree::FileKind::Script);
    CHECK_THAT(messages(names.diagnostics), Catch::Matchers::IsEmpty());
    auto diagnostics = Diagnostics { "t.endo" };
    auto const file = infer(std::move(names.file), Catalogue::builtIn(), {}, diagnostics);
    checkRules(file, Catalogue::builtIn(), {}, diagnostics);
    CHECK_FALSE(diagnostics.hasErrors());
    return messages(diagnostics.all() | std::ranges::to<std::vector>());
}

} // namespace

TEST_CASE("RuleOptionValues: a value that looks like an option", "[frontend][rules]")
{
    struct Row
    {
        std::string_view source;
        std::string_view reported;
    };

    for (auto const& [source, expected]: std::to_array<Row>({
             { .source = R"(& ls ("-l"))",
               .reported = "1:6 '-l' is passed to 'ls' as a name, not as an option -> "
                           "write it as a word: ls -l; or pass a list: ...([\"-l\"])\n" },
             { .source = "let f (pid: i64) = & kill (-9) (pid)",
               .reported = "1:27 '-9' is passed to 'kill' as a name, not as an option -> "
                           "write it as a word: kill -9; or pass a list: ...([\"-9\"])\n" },
             { .source = "let flag = \"-l\"\n& ls a (flag)",
               .reported = "2:8 '-l' is passed to 'ls' as a name, not as an option -> "
                           "write it as a word: ls -l; or pass a list: ...([\"-l\"])\n" },
             { .source = "let f () =\n    let flag = \"-l\"\n    & ls $\"{flag}a\"",
               .reported = "3:10 '-la' is passed to 'ls' as a name, not as an option -> "
                           "write it as a word: ls -la; or pass a list: ...([\"-la\"])\n" },
             { .source = R"(& timeout ("-v") 5 git)",
               .reported = "1:11 '-v' is passed to 'timeout' as a name, not as an option -> "
                           "write it as a word: timeout -v; or pass a list: ...([\"-v\"])\n" },
             { .source = R"(& git log | grep ("-a \"b"))",
               .reported = R"(1:18 '-a "b' is passed to 'grep' as a name, not as an option -> )"
                           "write it as a word: grep '-a \"b'; or pass a list: ...(['-a \"b'])\n" },
         }))
    {
        CAPTURE(source);
        CHECK(reported(source) == expected);
    }
}

TEST_CASE("RuleOptionValues: what is no mistake", "[frontend][rules]")
{
    for (auto const* const source: {
             // What the hint suggests.
             "& ls -l",
             R"(& ls ...(["-l"]))",
             // The text is not known.
             "let f (flag: str) = & ls (flag)",
             "let mut flag = \"-l\"\nflag <- \"a\"\n& ls (flag)",
             "let flag = \"-l\"\nlet f (flag: str) = & ls (flag)",
             "let f () =\n    let flag = \"-l\"\n    & ls -a (flag)\nlet g (x: str) = & ls (x)",
             "let g () =\n    let flag = \"-l\"\n    flag\nlet f (x: str) = & ls (x)",
             // No option.
             R"(& ls ("a") ("-") ("") (5))",
             R"(& ls *$"{"-l"}")",
             // Behind the end of the options, or as the value of one.
             R"(& ls -- ("-l"))",
             R"(& grep -e ("-v") a.txt)",
             "& head -n (-3) a.txt",
             // Any text will do, or the program gets it as it is.
             R"(& echo ("-n"))",
             R"(& git log ("--oneline"))",
             R"(& timeout 5 git log ("--oneline"))",
             R"(& timeout (5) git ("--oneline"))",
             R"(& timeout -s KILL 5 git ("--oneline"))",
         })
    {
        CAPTURE(source);
        CHECK_THAT(reported(source), Catch::Matchers::IsEmpty());
    }
}
