// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_container_properties.hpp>
#include <catch2/matchers/catch_matchers_range_equals.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/syntax/TestParser.hpp>

using namespace endo::frontend::syntax;
using testing::parsed;
using testing::shown;
using namespace std::string_view_literals;

namespace
{

/// The folder with the programs in the strict language.
constexpr auto Corpus = std::string_view { ENDO_STRICT_TESTS_DIR };

/// Correct programs that the parser does not read yet, as paths below the corpus folder.
/// This list must be empty before the branch is merged.
constexpr auto KnownProblems = std::array<std::string_view, 0> {};

/// A program of the corpus.
struct Program
{
    std::string name; ///< Its path below the corpus folder, with '/' between the parts.
    std::string source;
};

/// @return The whole content of a file.
[[nodiscard]] std::string readFile(std::filesystem::path const& path)
{
    auto stream = std::ifstream { path, std::ios::binary };
    REQUIRE(stream.is_open());
    return { std::istreambuf_iterator<char> { stream }, std::istreambuf_iterator<char> {} };
}

/// @return Every program of the corpus, ordered by name.
[[nodiscard]] std::vector<Program> corpus()
{
    auto programs = std::vector<Program> {};
    for (auto const& entry: std::filesystem::recursive_directory_iterator { Corpus })
        if (entry.is_regular_file() && entry.path().extension() == ".endo")
            programs.push_back({ .name = entry.path().lexically_relative(Corpus).generic_string(),
                                 .source = readFile(entry.path()) });
    std::ranges::sort(programs, {}, &Program::name);
    return programs;
}

/// @return What follows `directive` on each line that begins with it, without the spaces in between.
[[nodiscard]] std::vector<std::string> valuesOf(Program const& program, std::string_view directive)
{
    auto values = std::vector<std::string> {};
    for (auto const part: program.source | std::views::split('\n'))
    {
        auto const line = std::string_view { part };
        if (line.starts_with(directive))
            values.emplace_back(
                line.substr(std::min(line.find_first_not_of(' ', directive.size()), line.size())));
    }
    return values;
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

TEST_CASE("Corpus: every program in the folder for errors states one", "[frontend][corpus]")
{
    auto const statesNoError = [](Program const& program) {
        return program.name.starts_with("errors/") && errorsOf(program).empty();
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
        return std::isupper(static_cast<unsigned char>(fileName.front())) != 0;
    };
    CHECK_THAT(namesWhere(corpus(), isModule),
               Catch::Matchers::RangeEquals(
                   std::array { "completers/SshHosts.endo"sv, "errors/UntypedExport.endo"sv }));
}
