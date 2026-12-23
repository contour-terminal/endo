// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>
#include <catch2/matchers/catch_matchers_range_equals.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/syntax/TestCorpus.hpp>
#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using testing::parsed;
using testing::Program;
using testing::shown;
using testing::valuesOf;
using namespace std::string_view_literals;

namespace
{

/// Correct programs that the parser does not read yet, as paths below the corpus folder.
/// This list must be empty before the branch is merged.
constexpr auto KnownProblems = std::array<std::string_view, 0> {};

/// @return Every program of the corpus, ordered by name.
[[nodiscard]] std::vector<Program> corpus()
{
    return testing::corpus(ENDO_STRICT_TESTS_DIR);
}

/// @return The messages that the parser must report for a program; none if it must parse.
/// Errors of the checker are stated with `# expect-error:`; such a program parses.
[[nodiscard]] std::vector<std::string> parseErrorsOf(Program const& program)
{
    return valuesOf(program, "# expect-parse-error:");
}

/// @return All messages that a program expects, of the parser and of the checker.
[[nodiscard]] std::vector<std::string> errorsOf(Program const& program)
{
    auto errors = valuesOf(program, "# expect-error:");
    std::ranges::copy(parseErrorsOf(program), std::back_inserter(errors));
    return errors;
}

/// @return The names of the programs for which `isWrong` holds.
template <typename Predicate>
[[nodiscard]] std::vector<std::string> namesWhere(std::vector<Program> const& programs, Predicate isWrong)
{
    return programs | std::views::filter(isWrong) | std::views::transform(&Program::name)
           | std::ranges::to<std::vector>();
}

} // namespace

TEST_CASE("Corpus: every strict program parses, unless it expects an error of the parser",
          "[frontend][corpus]")
{
    auto const programs = corpus();
    REQUIRE_THAT(programs, !Catch::Matchers::IsEmpty());

    for (auto const& program: programs)
    {
        auto const result = parsed(program.source);
        auto const messages = shown(result, program.source);
        INFO(program.name);
        INFO(messages);
        auto const expected = parseErrorsOf(program);
        // A known problem that is gone must leave the list.
        if (std::ranges::contains(KnownProblems, program.name))
            CHECK_THAT(result.diagnostics, !Catch::Matchers::IsEmpty());
        else
            CHECK(result.diagnostics.size() == expected.size());
        for (auto const& text: expected)
            CHECK_THAT(messages, Catch::Matchers::ContainsSubstring(text));
    }
}

TEST_CASE("Corpus: most programs are looked at", "[frontend][corpus]")
{
    // Those that only endo-test can put together are left out, which must not become the rule.
    CHECK(corpus().size() > 1500);
}

TEST_CASE("Corpus: every program in the folder for errors states one", "[frontend][corpus]")
{
    auto const statesNoError = [](Program const& program) {
        // Some errors come only when the program runs: it then ends with an exit code.
        return program.name.starts_with("errors/") && errorsOf(program).empty()
               && valuesOf(program, "# expect-exit:").empty();
    };
    CHECK_THAT(namesWhere(corpus(), statesNoError), Catch::Matchers::IsEmpty());
}

TEST_CASE("Corpus: no program expects an error without a text", "[frontend][corpus]")
{
    auto const hasEmptyText = [](Program const& program) {
        return std::ranges::contains(errorsOf(program), std::string {});
    };
    CHECK_THAT(namesWhere(corpus(), hasEmptyText), Catch::Matchers::IsEmpty());
}

TEST_CASE("Corpus: known problems name existing files", "[frontend][corpus]")
{
    auto const programs = corpus();
    for (auto const name: KnownProblems)
    {
        INFO(name);
        CHECK(std::ranges::contains(programs, name, &Program::name));
    }
}

TEST_CASE("Corpus: every program uses the mode for the checker", "[frontend][corpus]")
{
    CHECK_THAT(namesWhere(corpus(),
                          [](Program const& program) {
                              return !std::ranges::contains(valuesOf(program, "# mode:"), "check");
                          }),
               Catch::Matchers::IsEmpty());
}

TEST_CASE("Corpus: only modules begin with an upper-case letter", "[frontend][corpus]")
{
    auto const isModule = [](Program const& program) {
        auto const fileName = std::string_view { program.name }.substr(program.name.rfind('/') + 1);
        // Converted tests keep their names, such as `String_open.endo`. No module has a `_` in its name.
        return std::isupper(static_cast<unsigned char>(fileName.front())) != 0 && !fileName.contains('_');
    };
    CHECK_THAT(namesWhere(corpus(), isModule),
               Catch::Matchers::RangeEquals(std::array { "completers/SshHosts.endo"sv,
                                                         "errors/RepeatedDefinition.endo"sv,
                                                         "errors/UntypedExport.endo"sv }));
}

TEST_CASE("Corpus: the lines of a program may end as on Windows", "[frontend][corpus]")
{
    auto const program = Program { .name = "t.endo", .source = "# mode: check\r\n# mode:\r\nprintln 1\r\n" };
    CHECK_THAT(valuesOf(program, "# mode:"), Catch::Matchers::RangeEquals(std::array { "check"sv, ""sv }));
}

TEST_CASE("Corpus: a program can count as a file of the session", "[frontend][corpus]")
{
    auto const pathOfOne = [](std::string_view directive) {
        return testing::pathOf(
                   { .name = "shell/a.endo", .source = std::string { directive } + "\nlet x = 1" })
            .generic_string();
    };
    CHECK(pathOfOne("# mode: check") == "shell/a.endo");
    CHECK(pathOfOne("# session-file: init") == "shell/init.endo");
    CHECK(pathOfOne("# session-file: directory-config") == "shell/.local-env.endo");
    CHECK(pathOfOne("# session-file: completer\r") == "shell/completers/a.endo");
    CHECK_FALSE(testing::sessionPath("prompt", "a.endo").has_value());

    auto const hasUnknownKind = [](Program const& program) {
        return std::ranges::any_of(valuesOf(program, "# session-file:"), [&](std::string const& kind) {
            return !testing::sessionPath(kind, program.name);
        });
    };
    CHECK_THAT(namesWhere(corpus(), hasUnknownKind), Catch::Matchers::IsEmpty());
}
