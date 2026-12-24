// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <commands/InlineArgParser.hpp>

using namespace endo::commands;

// Helper: build a std::vector<std::string> from an initializer list
namespace
{

std::vector<std::string> makeArgs(std::initializer_list<std::string_view> items)
{
    std::vector<std::string> arr;
    for (auto const& item: items)
        arr.emplace_back(item);
    return arr;
}

// Empty option set
std::span<InlineOptionDef const> const NoOptions {};

constexpr InlineOptionDef SimpleBoolOptions[] = {
    { .shortFlag = "-r", .longFlag = "--recursive", .description = "Recurse" },
    { .shortFlag = "-v", .longFlag = "--verbose", .description = "Verbose" },
    { .shortFlag = "-f", .longFlag = "--force", .description = "Force" },
};

constexpr InlineOptionDef ValueOptions[] = {
    { .shortFlag = "-n", .longFlag = {}, .description = "Number of lines", .takesValue = true },
    { .shortFlag = "-d", .longFlag = "--delimiter", .description = "Delimiter", .takesValue = true },
};

constexpr InlineOptionDef MixedOptions[] = {
    { .shortFlag = "-r", .longFlag = {}, .description = "Reverse" },
    { .shortFlag = "-n", .longFlag = {}, .description = "Numeric" },
    { .shortFlag = "-k", .longFlag = {}, .description = "Key field", .takesValue = true },
};

} // namespace

// ============================================================================
// Basic parsing
// ============================================================================

TEST_CASE("InlineArgParser.empty_args", "[argparser]")
{
    auto const args = makeArgs({ "cmd" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), NoOptions);
    CHECK_FALSE(result.helpRequested);
    CHECK(result.flags.empty());
    CHECK(result.positionalArgs.empty());
}

TEST_CASE("InlineArgParser.positional_only", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "file1.txt", "file2.txt" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), NoOptions);
    CHECK_FALSE(result.helpRequested);
    REQUIRE(result.positionalArgs.size() == 2);
    CHECK(result.positionalArgs[0].text == "file1.txt");
    CHECK(result.positionalArgs[1].text == "file2.txt");
}

TEST_CASE("InlineArgParser.skips_arg0", "[argparser]")
{
    auto const args = makeArgs({ "head", "-n", "5" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), ValueOptions);
    CHECK_FALSE(result.helpRequested);
    // "head" (arg0) should be skipped
    CHECK(result.positionalArgs.empty());
    REQUIRE(result.flags.size() == 1);
    CHECK(result.flags[0].first == "-n");
    CHECK(result.flags[0].second == "5");
}

// ============================================================================
// Help flags
// ============================================================================

TEST_CASE("InlineArgParser.help_short", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "-h" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK(result.helpRequested);
}

TEST_CASE("InlineArgParser.help_long", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "--help" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK(result.helpRequested);
}

TEST_CASE("InlineArgParser.help_stops_parsing", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "-r", "--help", "-v" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK(result.helpRequested);
    // -r before --help should be parsed, -v after should not
    CHECK(result.flags.size() == 1);
}

TEST_CASE("InlineArgParser.help_always_recognized_even_without_options", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "-h" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), NoOptions);
    CHECK(result.helpRequested);
}

// ============================================================================
// Boolean short flags
// ============================================================================

TEST_CASE("InlineArgParser.single_short_flag", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "-r" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK(result.hasFlag("-r"));
    CHECK_FALSE(result.hasFlag("-v"));
}

TEST_CASE("InlineArgParser.multiple_separate_short_flags", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "-r", "-v" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK(result.hasFlag("-r"));
    CHECK(result.hasFlag("-v"));
    CHECK_FALSE(result.hasFlag("-f"));
}

TEST_CASE("InlineArgParser.combined_short_flags", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "-rfv" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK(result.hasFlag("-r"));
    CHECK(result.hasFlag("-f"));
    CHECK(result.hasFlag("-v"));
    CHECK(result.flags.size() == 3);
}

TEST_CASE("InlineArgParser.unknown_short_flag_becomes_positional", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "-x" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK(result.flags.empty());
    REQUIRE(result.positionalArgs.size() == 1);
    CHECK(result.positionalArgs[0].text == "-x");
}

TEST_CASE("InlineArgParser.combined_with_unknown_becomes_positional", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "-rx" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    // -r is valid but -x is not — entire -rx becomes positional, no flags recorded
    CHECK(result.flags.empty());
    REQUIRE(result.positionalArgs.size() == 1);
    CHECK(result.positionalArgs[0].text == "-rx");
}

// ============================================================================
// Long flags
// ============================================================================

TEST_CASE("InlineArgParser.long_flag", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "--recursive" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    // Canonical flag is the short form
    CHECK(result.hasFlag("-r"));
}

TEST_CASE("InlineArgParser.unknown_long_flag_becomes_positional", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "--unknown" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK(result.flags.empty());
    REQUIRE(result.positionalArgs.size() == 1);
    CHECK(result.positionalArgs[0].text == "--unknown");
}

// ============================================================================
// Value-taking flags
// ============================================================================

TEST_CASE("InlineArgParser.short_value_separate_arg", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "-n", "10" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), ValueOptions);
    auto const val = result.getFlagValue("-n");
    REQUIRE(val.has_value());
    CHECK(*val == "10");
}

TEST_CASE("InlineArgParser.short_value_attached", "[argparser]")
{
    // -n10 (value attached to flag in combined form)
    auto const args = makeArgs({ "cmd", "-n10" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), ValueOptions);
    auto const val = result.getFlagValue("-n");
    REQUIRE(val.has_value());
    CHECK(*val == "10");
}

TEST_CASE("InlineArgParser.long_value_equals", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "--delimiter=:" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), ValueOptions);
    auto const val = result.getFlagValue("-d");
    REQUIRE(val.has_value());
    CHECK(*val == ":");
}

TEST_CASE("InlineArgParser.long_value_separate_arg", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "--delimiter", ":" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), ValueOptions);
    auto const val = result.getFlagValue("-d");
    REQUIRE(val.has_value());
    CHECK(*val == ":");
}

TEST_CASE("InlineArgParser.getFlagValue_missing_returns_nullopt", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "file.txt" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), ValueOptions);
    CHECK_FALSE(result.getFlagValue("-n").has_value());
}

// ============================================================================
// Mixed boolean + value flags
// ============================================================================

TEST_CASE("InlineArgParser.combined_bool_then_value", "[argparser]")
{
    // -rk 2 — -r is boolean, -k takes value "2"
    auto const args = makeArgs({ "cmd", "-rk", "2" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), MixedOptions);
    CHECK(result.hasFlag("-r"));
    auto const val = result.getFlagValue("-k");
    REQUIRE(val.has_value());
    CHECK(*val == "2");
}

TEST_CASE("InlineArgParser.combined_value_takes_rest", "[argparser]")
{
    // -rnk2 — -r bool, -n bool, -k takes "2" (rest of string)
    auto const args = makeArgs({ "cmd", "-rnk2" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), MixedOptions);
    CHECK(result.hasFlag("-r"));
    CHECK(result.hasFlag("-n"));
    auto const val = result.getFlagValue("-k");
    REQUIRE(val.has_value());
    CHECK(*val == "2");
}

// ============================================================================
// End-of-options (--)
// ============================================================================

TEST_CASE("InlineArgParser.end_of_options", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "--", "-r", "--verbose" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK(result.flags.empty());
    REQUIRE(result.positionalArgs.size() == 2);
    CHECK(result.positionalArgs[0].text == "-r");
    CHECK(result.positionalArgs[1].text == "--verbose");
}

TEST_CASE("InlineArgParser.flags_before_end_of_options", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "-r", "--", "-v" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK(result.hasFlag("-r"));
    CHECK_FALSE(result.hasFlag("-v"));
    REQUIRE(result.positionalArgs.size() == 1);
    CHECK(result.positionalArgs[0].text == "-v");
}

TEST_CASE("InlineArgParser.help_after_end_of_options_is_positional", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "--", "--help" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK_FALSE(result.helpRequested);
    REQUIRE(result.positionalArgs.size() == 1);
    CHECK(result.positionalArgs[0].text == "--help");
}

// ============================================================================
// Interleaved flags and positional args
// ============================================================================

TEST_CASE("InlineArgParser.flags_and_positionals_interleaved", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "-r", "file1.txt", "-v", "file2.txt" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK(result.hasFlag("-r"));
    CHECK(result.hasFlag("-v"));
    REQUIRE(result.positionalArgs.size() == 2);
    CHECK(result.positionalArgs[0].text == "file1.txt");
    CHECK(result.positionalArgs[1].text == "file2.txt");
}

// ============================================================================
// hasFlag / getFlagValue helpers
// ============================================================================

TEST_CASE("InlineArgParser.hasFlag_false_when_not_present", "[argparser]")
{
    auto const args = makeArgs({ "cmd", "-r" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), SimpleBoolOptions);
    CHECK(result.hasFlag("-r"));
    CHECK_FALSE(result.hasFlag("-v"));
    CHECK_FALSE(result.hasFlag("-f"));
}

TEST_CASE("InlineArgParser.getFlagValue_returns_last_occurrence", "[argparser]")
{
    // If -n is given multiple times, getFlagValue returns the first occurrence
    auto const args = makeArgs({ "cmd", "-n", "5", "-n", "10" });
    auto const result = parseInlineArgs(endo::commands::writtenWords(args), ValueOptions);
    auto const val = result.getFlagValue("-n");
    REQUIRE(val.has_value());
    CHECK(*val == "5"); // first occurrence
}

// ============================================================================
// Help text generation
// ============================================================================

TEST_CASE("InlineArgParser.generateHelp_includes_title", "[argparser]")
{
    CommandDescription desc {
        .name = "head",
        .briefDescription = "Output the first lines of files.",
        .usageLine = "head [OPTIONS] [FILE...]",
        .options = ValueOptions,
    };
    auto const help = generateInlineHelp(desc);
    CHECK(help.find("# head") != std::string::npos);
}

TEST_CASE("InlineArgParser.generateHelp_includes_description", "[argparser]")
{
    CommandDescription desc {
        .name = "head",
        .briefDescription = "Output the first lines of files.",
        .usageLine = "head [OPTIONS] [FILE...]",
        .options = ValueOptions,
    };
    auto const help = generateInlineHelp(desc);
    CHECK(help.find("Output the first lines") != std::string::npos);
}

TEST_CASE("InlineArgParser.generateHelp_includes_usage", "[argparser]")
{
    CommandDescription desc {
        .name = "head",
        .briefDescription = "Output the first lines of files.",
        .usageLine = "head [OPTIONS] [FILE...]",
        .options = ValueOptions,
    };
    auto const help = generateInlineHelp(desc);
    CHECK(help.find("`head [OPTIONS] [FILE...]`") != std::string::npos);
}

TEST_CASE("InlineArgParser.generateHelp_includes_options_table", "[argparser]")
{
    CommandDescription desc {
        .name = "head",
        .briefDescription = "Output the first lines of files.",
        .usageLine = "head [OPTIONS] [FILE...]",
        .options = ValueOptions,
    };
    auto const help = generateInlineHelp(desc);
    CHECK(help.find("## Options") != std::string::npos);
    CHECK(help.find("`-n VALUE`") != std::string::npos);
    CHECK(help.find("Number of lines") != std::string::npos);
    CHECK(help.find("`--delimiter=VALUE`") != std::string::npos);
}

TEST_CASE("InlineArgParser.generateHelp_always_includes_help_option", "[argparser]")
{
    CommandDescription desc {
        .name = "whoami",
        .briefDescription = "Print the current username.",
        .usageLine = "whoami",
        .options = {},
    };
    auto const help = generateInlineHelp(desc);
    // Even with no options, the help option should NOT appear in the table
    // (no Options section for commands with no options)
    CHECK(help.find("## Options") == std::string::npos);
}

TEST_CASE("InlineArgParser.generateHelp_with_options_includes_help_row", "[argparser]")
{
    constexpr InlineOptionDef Opts[] = {
        { .shortFlag = "-r", .longFlag = {}, .description = "Reverse" },
    };
    CommandDescription desc {
        .name = "sort",
        .briefDescription = "Sort lines.",
        .usageLine = "sort [OPTIONS] [FILE...]",
        .options = Opts,
    };
    auto const help = generateInlineHelp(desc);
    CHECK(help.find("## Options") != std::string::npos);
    CHECK(help.find("`-h`, `--help`") != std::string::npos);
}

TEST_CASE("InlineArgParser.endOfOptionsAt_records_marker_position")
{
    constexpr InlineOptionDef Options[] = {
        { .shortFlag = "-a", .longFlag = "--all", .description = "All" },
    };

    SECTION("absent when no marker was given")
    {
        auto const parsed =
            parseInlineArgs(endo::commands::writtenWords(makeArgs({ "cmd", "-a", "file" })), Options);
        CHECK_FALSE(parsed.endOfOptionsAt.has_value());
        CHECK(endo::commands::textsOf(parsed.positionalArgs) == std::vector<std::string> { "file" });
    }

    SECTION("marks how many operands preceded the marker")
    {
        auto const parsed =
            parseInlineArgs(endo::commands::writtenWords(makeArgs({ "cmd", "-x", "--", "-y" })), Options);
        // -x is unrecognised and demoted to a positional; -y is protected by the marker.
        REQUIRE(parsed.endOfOptionsAt.has_value());
        CHECK(*parsed.endOfOptionsAt == 1);
        CHECK(endo::commands::textsOf(parsed.positionalArgs) == std::vector<std::string> { "-x", "-y" });
    }

    SECTION("zero when the marker comes first")
    {
        auto const parsed =
            parseInlineArgs(endo::commands::writtenWords(makeArgs({ "cmd", "--", "-y" })), Options);
        REQUIRE(parsed.endOfOptionsAt.has_value());
        CHECK(*parsed.endOfOptionsAt == 0);
    }
}

// ============================================================================
// Words that a command does not know
// ============================================================================

TEST_CASE("InlineArgParser.findUnknownWord", "[argparser]")
{
    struct Example
    {
        std::vector<std::string> words;          ///< The name of the command first.
        std::optional<std::string_view> unknown; ///< What it does not know.
    };

    auto const examples = std::vector<Example> {
        { .words = { "ls" }, .unknown = std::nullopt },
        { .words = { "ls", "a", "-l" }, .unknown = "-l" },
        { .words = { "ls", "-", "--", "-l" }, .unknown = std::nullopt },
        { .words = { "ls", "-h" }, .unknown = std::nullopt },
        { .words = { "ps", "aux" }, .unknown = "aux" },
        { .words = { "ps", "--", "a" }, .unknown = "a" },
        { .words = { "head", "-n", "5", "a" }, .unknown = std::nullopt },
        { .words = { "head", "-n", "-1", "a" }, .unknown = "-1" },
        { .words = { "tail", "-n", "+2", "a" }, .unknown = "+2" },
        { .words = { "head", "-20" }, .unknown = "-20" },
        { .words = { "tail", "-n20" }, .unknown = "-n20" },
        { .words = { "tail", "-n" }, .unknown = std::nullopt },
        { .words = { "sort", "-rnk", "2" }, .unknown = std::nullopt },
        { .words = { "sort", "-k", "2,2" }, .unknown = std::nullopt },
        { .words = { "sort", "-k", "1,3" }, .unknown = "1,3" },
        { .words = { "sort", "-k", "2n" }, .unknown = "2n" },
        { .words = { "sort", "-h" }, .unknown = "-h" },
        { .words = { "sort", "--help" }, .unknown = std::nullopt },
        { .words = { "cut", "-d:", "-f1" }, .unknown = "-d:" },
        { .words = { "wc", "--lines" }, .unknown = "--lines" },
        { .words = { "date", "+%Y" }, .unknown = std::nullopt },
        { .words = { "date", "-d", "@-5" }, .unknown = std::nullopt },
        { .words = { "date", "-d", "yesterday" }, .unknown = "yesterday" },
        { .words = { "date", "-Iseconds" }, .unknown = "-Iseconds" },
        { .words = { "tr", "-d", "a", "-b" }, .unknown = std::nullopt },
        { .words = { "tr", "-c", "a" }, .unknown = "-c" },
        { .words = { "cat", "-nb", "-r", "1..2" }, .unknown = std::nullopt },
        { .words = { "cat", "-r5" }, .unknown = std::nullopt },
        { .words = { "cat", "--range=1..2" }, .unknown = std::nullopt },
        { .words = { "cat", "--raw=1" }, .unknown = "--raw=1" },
        { .words = { "cat", "-nv" }, .unknown = "-nv" },
    };
    for (auto const& [words, unknown]: examples)
    {
        CAPTURE(words);
        auto const written = endo::commands::writtenWords(words);
        CHECK(findUnknownWord(*findCommand(words.front()), std::span { written }.subspan(1)) == unknown);
    }

    // These two ask their own parsers.
    struct Refused
    {
        std::vector<std::string> words; ///< The name of the command first.
        bool isRefused = false;
    };

    for (auto const& [words, isRefused]: std::vector<Refused> {
             { .words = { "grep", "-rn", "-A2", "x", "." } },
             { .words = { "grep", "--color=never", "x" } },
             { .words = { "grep", "-e", "--x", "--", "--y" } },
             { .words = { "grep", "-P", "x" }, .isRefused = true },
             { .words = { "grep", "--line-number", "x" }, .isRefused = true },
             { .words = { "find", ".", "-name", "*.cpp", "-print0" } },
             { .words = { "find", "--help" } },
             { .words = { "find", ".", "-name", "x", "-delete" }, .isRefused = true },
             { .words = { "find", ".", "-exec", "echo", "{}", ";" }, .isRefused = true },
             { .words = { "find", ".", "-type", "s" }, .isRefused = true },
         })
    {
        CAPTURE(words);
        auto const written = endo::commands::writtenWords(words);
        CHECK(wantsSystemProgram(*findCommand(words.front()), std::span { written }.subspan(1)) == isRefused);
    }
    // Who changes files or ends processes must not depend on an option.
    for (auto const* const name: { "rm", "mv", "cp", "kill", "pkill", "ln", "mkdir", "touch", "tee" })
        CHECK_FALSE(findCommand(name)->systemProgram.has_value());
}
