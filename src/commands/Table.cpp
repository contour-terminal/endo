// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <iterator>
#include <span>
#include <string_view>

#include <commands/Commands.hpp>
#include <commands/Table.hpp>

namespace endo::commands
{

namespace
{
    // clang-format off

    constexpr InlineOptionDef CatOptions[] = {
        { .shortFlag = "-n", .longFlag = "--number",          .description = "Number all output lines" },
        { .shortFlag = "-b", .longFlag = "--number-nonblank", .description = "Number non-blank output lines (overrides -n)" },
        { .shortFlag = "-s", .longFlag = "--squeeze-blank",   .description = "Suppress repeated empty output lines" },
        { .shortFlag = "-E", .longFlag = "--show-ends",       .description = "Display $ at end of each line" },
        { .shortFlag = "-T", .longFlag = "--show-tabs",       .description = "Display TAB characters as ^I" },
        { .shortFlag = "-A", .longFlag = "--show-all",        .description = "Equivalent to -ET" },
        { .shortFlag = "-r", .longFlag = "--range",           .description = "Show only lines in the given START..END range", .takesValue = true },
        { .shortFlag = "-c", .longFlag = "--columns",         .description = "Target image width in terminal columns", .takesValue = true },
        { .shortFlag = "-R", .longFlag = "--rows",            .description = "Target image height in terminal rows", .takesValue = true },
        { .shortFlag = {},   .longFlag = "--indent",          .description = "Left margin for rendered markdown, in columns (default 1)", .takesValue = true },
        { .shortFlag = {},   .longFlag = "--raw",             .description = "Disable all rendering (markdown, images, highlighting)" },
    };

    constexpr InlineOptionDef CutOptions[] = {
        { .shortFlag = "-d", .longFlag = {}, .description = "Field delimiter (default: tab)", .takesValue = true },
        { .shortFlag = "-f", .longFlag = {}, .description = "Select fields (e.g., 1, 1-3, 1,3)", .takesValue = true },
        { .shortFlag = "-c", .longFlag = {}, .description = "Select characters (e.g., 1-5, 3)", .takesValue = true },
    };

    constexpr InlineOptionDef EchoOptions[] = {
        { .shortFlag = "-n", .longFlag = {},    .description = "Do not output the trailing newline" },
        { .shortFlag = "-e", .longFlag = {},    .description = "Enable interpretation of backslash escapes" },
    };

    constexpr InlineOptionDef HeadOptions[] = {
        { .shortFlag = "-n", .longFlag = {}, .description = "Number of lines (default: 10)", .takesValue = true },
    };

    constexpr InlineOptionDef SortOptions[] = {
        { .shortFlag = "-r", .longFlag = {}, .description = "Reverse sort order" },
        { .shortFlag = "-n", .longFlag = {}, .description = "Compare according to numerical value" },
        { .shortFlag = "-u", .longFlag = {}, .description = "Output only unique lines" },
        { .shortFlag = "-k", .longFlag = {}, .description = "Sort by key field number", .takesValue = true },
    };

    constexpr InlineOptionDef TailOptions[] = {
        { .shortFlag = "-n", .longFlag = {}, .description = "Number of lines (default: 10)", .takesValue = true },
        { .shortFlag = "-f", .longFlag = {}, .description = "Follow: output appended data as file grows" },
    };

    constexpr InlineOptionDef TeeOptions[] = {
        { .shortFlag = "-a", .longFlag = "--append", .description = "Append to files instead of overwriting" },
    };

    constexpr InlineOptionDef TrOptions[] = {
        { .shortFlag = "-d", .longFlag = {}, .description = "Delete characters in SET1" },
        { .shortFlag = "-s", .longFlag = {}, .description = "Squeeze repeated output characters" },
    };

    constexpr InlineOptionDef UniqOptions[] = {
        { .shortFlag = "-c", .longFlag = {}, .description = "Prefix lines with occurrence count" },
        { .shortFlag = "-d", .longFlag = {}, .description = "Only print duplicate lines" },
        { .shortFlag = "-i", .longFlag = {}, .description = "Ignore case when comparing" },
    };

    constexpr InlineOptionDef WcOptions[] = {
        { .shortFlag = "-l", .longFlag = {}, .description = "Print line count" },
        { .shortFlag = "-w", .longFlag = {}, .description = "Print word count" },
        { .shortFlag = "-c", .longFlag = {}, .description = "Print character count" },
    };

    /// Sorted by name: findCommand() relies on it.
    constexpr CommandDescription Commands[] = {
        { .name = "basename",  .briefDescription = "Strip directory and suffix from pathname.",
          .usageLine = "basename PATH [SUFFIX]",
          .options = {}, .run = &runBasename, .acceptsFileArgs = true, .fileArgsRepeatable = false },
        { .name = "cat",       .briefDescription = "Concatenate and display files.",
          .usageLine = "cat [OPTIONS] [FILE...]",
          .options = CatOptions, .run = &runCat, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "cut",       .briefDescription = "Extract fields or characters from lines.",
          .usageLine = "cut [OPTIONS] [FILE...]",
          .options = CutOptions, .run = &runCut, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "dirname",   .briefDescription = "Strip last component from pathname.",
          .usageLine = "dirname PATH",
          .options = {}, .run = &runDirname, .acceptsFileArgs = true, .fileArgsRepeatable = false },
        { .name = "echo",      .briefDescription = "Write arguments to standard output.",
          .usageLine = "echo [OPTIONS] [STRING...]",
          .options = EchoOptions, .run = &runEcho },
        { .name = "head",      .briefDescription = "Output the first lines of files.",
          .usageLine = "head [OPTIONS] [FILE...]",
          .options = HeadOptions, .run = &runHead, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "sort",      .briefDescription = "Sort lines of text.",
          .usageLine = "sort [OPTIONS] [FILE...]",
          .options = SortOptions, .run = &runSort, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "tail",      .briefDescription = "Output the last lines of files.",
          .usageLine = "tail [OPTIONS] [FILE...]",
          .options = TailOptions, .run = &runTail, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "tee",       .briefDescription = "Read stdin, write to stdout and files.",
          .usageLine = "tee [OPTIONS] [FILE...]",
          .options = TeeOptions, .run = &runTee, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "tr",        .briefDescription = "Translate or delete characters.",
          .usageLine = "tr [OPTIONS] SET1 [SET2]",
          .options = TrOptions, .run = &runTr },
        { .name = "uniq",      .briefDescription = "Filter adjacent duplicate lines.",
          .usageLine = "uniq [OPTIONS] [FILE]",
          .options = UniqOptions, .run = &runUniq, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "wc",        .briefDescription = "Count lines, words, and characters.",
          .usageLine = "wc [OPTIONS] [FILE...]",
          .options = WcOptions, .run = &runWc, .acceptsFileArgs = true, .fileArgsRepeatable = true },
    };

    // clang-format on

    static_assert(std::ranges::is_sorted(Commands, {}, &CommandDescription::name));
} // namespace

std::span<CommandDescription const> commandTable() noexcept
{
    return Commands;
}

CommandDescription const* findCommand(std::string_view name) noexcept
{
    auto const* const row = std::ranges::lower_bound(Commands, name, {}, &CommandDescription::name);
    return row != std::ranges::end(Commands) && row->name == name ? row : nullptr;
}

} // namespace endo::commands
