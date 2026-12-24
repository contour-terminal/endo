// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <span>
#include <string_view>

#include <commands/Commands.hpp>
#include <commands/InlineArgParser.hpp>
#include <commands/Table.hpp>
#include <commands/TimeoutCommand.hpp>

namespace endo::commands
{

namespace
{
    // clang-format off

    constexpr InlineOptionDef CalOptions[] = {
        { .shortFlag = "-3", .longFlag = "--three",    .description = "Show previous, current, and next month" },
        { .shortFlag = "-y", .longFlag = "--year",     .description = "Show the entire year" },
        { .shortFlag = "-m", .longFlag = "--monday",   .description = "Start the week on Monday (ISO 8601)" },
        { .shortFlag = "-s", .longFlag = "--sunday",   .description = "Start the week on Sunday" },
        { .shortFlag = "-n", .longFlag = "--no-color", .description = "Disable colorized output even on a terminal" },
    };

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

    constexpr InlineOptionDef ClipOptions[] = {
        { .shortFlag = "-t", .longFlag = "--type", .description = "MIME type of the data (default: text/plain)", .takesValue = true },
        { .shortFlag = "-p", .longFlag = "--primary", .description = "Copy to the primary selection instead of the clipboard" },
    };

    constexpr InlineOptionDef CpOptions[] = {
        { .shortFlag = "-r", .longFlag = "--recursive",  .description = "Copy directories recursively" },
        { .shortFlag = "-f", .longFlag = "--force",      .description = "Force overwrite" },
        { .shortFlag = "-n", .longFlag = "--no-clobber", .description = "Do not overwrite existing files" },
        { .shortFlag = "-v", .longFlag = "--verbose",    .description = "Explain what is being done" },
    };

    constexpr InlineOptionDef CutOptions[] = {
        { .shortFlag = "-d", .longFlag = {}, .description = "Field delimiter (default: tab)", .takesValue = true },
        { .shortFlag = "-f", .longFlag = {}, .description = "Select fields (e.g., 1, 1-3, 1,3)", .takesValue = true },
        { .shortFlag = "-c", .longFlag = {}, .description = "Select characters (e.g., 1-5, 3)", .takesValue = true },
    };

    constexpr InlineOptionDef DateOptions[] = {
        { .shortFlag = "-u", .longFlag = "--utc",    .description = "Use UTC instead of local time" },
        { .shortFlag = {},   .longFlag = "--epoch",  .description = "Print seconds since Unix epoch" },
        { .shortFlag = {},   .longFlag = "--iso",    .description = "Print in ISO 8601 format" },
        { .shortFlag = "-f", .longFlag = "--format", .description = "Use custom format (strftime)", .takesValue = true },
        { .shortFlag = "-d", .longFlag = "--date",   .description = "Display given date instead of now", .takesValue = true,
          .knowsValue = [](std::string_view value) { return parseEpoch(value).has_value(); } },
    };

    constexpr InlineOptionDef EchoOptions[] = {
        { .shortFlag = "-n", .longFlag = {},    .description = "Do not output the trailing newline" },
        { .shortFlag = "-e", .longFlag = {},    .description = "Enable interpretation of backslash escapes" },
    };

    constexpr InlineOptionDef HeadOptions[] = {
        { .shortFlag = "-n", .longFlag = {}, .description = "Number of lines (default: 10)", .takesValue = true,
          .knowsValue = [](std::string_view value) { return parseLineCount(value).has_value(); } },
    };

    constexpr InlineOptionDef LnOptions[] = {
        { .shortFlag = "-s", .longFlag = {}, .description = "Create symbolic link" },
        { .shortFlag = "-f", .longFlag = {}, .description = "Remove existing destination (incl. dangling symlink)" },
        { .shortFlag = "-n", .longFlag = "--no-dereference",
          .description = "Treat a symlink at the destination as a normal file" },
        { .shortFlag = "-t", .longFlag = "--target-directory",
          .description = "Create all links inside the given directory", .takesValue = true },
        { .shortFlag = "-v", .longFlag = {}, .description = "Explain what is being done" },
    };

    constexpr InlineOptionDef MkdirOptions[] = {
        { .shortFlag = "-p", .longFlag = "--parents", .description = "Create parent directories as needed" },
        { .shortFlag = "-v", .longFlag = "--verbose", .description = "Print a message for each created directory" },
    };

    constexpr InlineOptionDef MktempOptions[] = {
        { .shortFlag = "-d", .longFlag = {}, .description = "Create a directory instead of a file" },
        { .shortFlag = "-p", .longFlag = {}, .description = "Use DIR as the base directory", .takesValue = true },
    };

    constexpr InlineOptionDef MvOptions[] = {
        { .shortFlag = "-f", .longFlag = "--force",       .description = "Do not prompt before overwriting" },
        { .shortFlag = "-n", .longFlag = "--no-clobber",  .description = "Do not overwrite existing files" },
        { .shortFlag = "-v", .longFlag = "--verbose",     .description = "Explain what is being done" },
        { .shortFlag = "-i", .longFlag = "--interactive", .description = "Prompt before overwrite" },
    };

    constexpr InlineOptionDef NprocOptions[] = {
        { .shortFlag = {}, .longFlag = "--all",    .description = "Print the number of installed processors" },
        { .shortFlag = {}, .longFlag = "--ignore", .description = "Exclude N processing units", .takesValue = true },
    };

    constexpr InlineOptionDef PgrepOptions[] = {
        { .shortFlag = "-f", .longFlag = {}, .description = "Match against the full command line" },
        { .shortFlag = "-x", .longFlag = {}, .description = "Require exact (anchored) match" },
        { .shortFlag = "-i", .longFlag = {}, .description = "Case-insensitive match" },
        { .shortFlag = "-v", .longFlag = {}, .description = "Invert the match (select non-matching processes)" },
        { .shortFlag = "-c", .longFlag = {}, .description = "Print count of matched processes" },
        { .shortFlag = "-l", .longFlag = {}, .description = "Print process name along with the PID" },
        { .shortFlag = "-n", .longFlag = {}, .description = "Match only the newest process" },
        { .shortFlag = "-o", .longFlag = {}, .description = "Match only the oldest process" },
        { .shortFlag = "-u", .longFlag = {}, .description = "Restrict to processes owned by USER[,USER]", .takesValue = true },
        { .shortFlag = "-d", .longFlag = {}, .description = "Delimiter between printed PIDs", .takesValue = true },
    };

    constexpr InlineOptionDef PidofOptions[] = {
        { .shortFlag = "-s", .longFlag = {}, .description = "Single shot: print at most one PID" },
        { .shortFlag = "-q", .longFlag = {}, .description = "Quiet: no output, exit status only" },
        { .shortFlag = "-S", .longFlag = "--separator", .description = "Separator between printed PIDs", .takesValue = true },
        { .shortFlag = "-d", .longFlag = {}, .description = "Separator between printed PIDs (sysvinit alias)", .takesValue = true },
        { .shortFlag = "-o", .longFlag = {}, .description = "Omit PID[,PID] from the result", .takesValue = true },
    };

    constexpr InlineOptionDef PkillOptions[] = {
        { .shortFlag = "-s", .longFlag = {}, .description = "Signal to send (name or number)", .takesValue = true },
        { .shortFlag = "-f", .longFlag = {}, .description = "Match against the full command line" },
        { .shortFlag = "-x", .longFlag = {}, .description = "Require exact (anchored) match" },
        { .shortFlag = "-i", .longFlag = {}, .description = "Case-insensitive match" },
        { .shortFlag = "-c", .longFlag = {}, .description = "Print count of matched processes" },
        { .shortFlag = "-l", .longFlag = {}, .description = "List matched processes without signalling" },
        { .shortFlag = "-n", .longFlag = {}, .description = "Match only the newest process" },
        { .shortFlag = "-o", .longFlag = {}, .description = "Match only the oldest process" },
        { .shortFlag = "-u", .longFlag = {}, .description = "Restrict to processes owned by USER[,USER]", .takesValue = true },
    };

    constexpr InlineOptionDef RmOptions[] = {
        { .shortFlag = "-r", .longFlag = "--recursive", .description = "Remove directories and their contents recursively" },
        { .shortFlag = "-f", .longFlag = "--force",     .description = "Ignore nonexistent files, never prompt" },
        { .shortFlag = "-i", .longFlag = {},            .description = "Prompt before every removal" },
        { .shortFlag = "-d", .longFlag = "--dir",       .description = "Remove empty directories" },
        { .shortFlag = "-v", .longFlag = "--verbose",   .description = "Explain what is being done" },
    };

    constexpr InlineOptionDef SortOptions[] = {
        { .shortFlag = "-r", .longFlag = {}, .description = "Reverse sort order" },
        { .shortFlag = "-n", .longFlag = {}, .description = "Compare according to numerical value" },
        { .shortFlag = "-u", .longFlag = {}, .description = "Output only unique lines" },
        { .shortFlag = "-k", .longFlag = {}, .description = "Sort by key field number", .takesValue = true,
          .knowsValue = [](std::string_view value) { return parseSortKey(value).has_value(); } },
    };

    constexpr InlineOptionDef TailOptions[] = {
        { .shortFlag = "-n", .longFlag = {}, .description = "Number of lines (default: 10)", .takesValue = true,
          .knowsValue = [](std::string_view value) { return parseLineCount(value).has_value(); } },
        { .shortFlag = "-f", .longFlag = {}, .description = "Follow: output appended data as file grows" },
    };

    constexpr InlineOptionDef TeeOptions[] = {
        { .shortFlag = "-a", .longFlag = "--append", .description = "Append to files instead of overwriting" },
    };

    constexpr InlineOptionDef TouchOptions[] = {
        { .shortFlag = "-c", .longFlag = "--no-create", .description = "Do not create files" },
    };

    constexpr InlineOptionDef TrOptions[] = {
        { .shortFlag = "-d", .longFlag = {}, .description = "Delete characters in SET1" },
        { .shortFlag = "-s", .longFlag = {}, .description = "Squeeze repeated output characters" },
    };

    constexpr InlineOptionDef UnameOptions[] = {
        { .shortFlag = "-s", .longFlag = {}, .description = "Print kernel name" },
        { .shortFlag = "-n", .longFlag = {}, .description = "Print network node hostname" },
        { .shortFlag = "-r", .longFlag = {}, .description = "Print kernel release" },
        { .shortFlag = "-m", .longFlag = {}, .description = "Print machine hardware name" },
        { .shortFlag = "-a", .longFlag = {}, .description = "Print all information" },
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

    constexpr InlineOptionDef WhichOptions[] = {
        { .shortFlag = "-a", .longFlag = "--all",        .description = "Print all matching executables in PATH, not just the first" },
        { .shortFlag = "-i", .longFlag = "--read-alias", .description = "Also show aliases (not yet implemented)" },
    };

    /// For commands that take `-h` for something that they do not have, as `sort -h`.
    constexpr auto KnowsOnlyLongHelp = SystemProgram { .shortHelp = SystemProgram::ShortHelp::Unknown };

    /// Sorted by name: findCommand() relies on it.
    constexpr CommandDescription Commands[] = {
        { .name = "basename",  .briefDescription = "Strip directory and suffix from pathname.",
          .usageLine = "basename PATH [SUFFIX]",
          .options = {}, .run = &runBasename, .acceptsFileArgs = true, .fileArgsRepeatable = false },
        { .name = "cal",       .briefDescription = "Display a colorful calendar for a month or year.",
          .usageLine = "cal [OPTIONS] [[MONTH] YEAR]",
          .options = CalOptions,
          .run = &runCal },
        { .name = "cat",       .briefDescription = "Concatenate and display files.",
          .usageLine = "cat [OPTIONS] [FILE...]",
          .options = CatOptions, .run = &runCat, .acceptsFileArgs = true, .fileArgsRepeatable = true,
          .systemProgram = SystemProgram { .valueInWord = SystemProgram::ValueInWord::Known } },
        { .name = "cd",        .briefDescription = "Change the working directory.",
          .usageLine = "cd [DIRECTORY | -]",
          .options = {}, .run = &runCd, .acceptsFileArgs = true, .changesProcess = true },
        { .name = "clip",      .briefDescription = "Copy standard input or text to the clipboard via the terminal.",
          .usageLine = "clip [OPTIONS] [TEXT...]",
          .options = ClipOptions,
          .run = &runClip },
        { .name = "cp",        .briefDescription = "Copy files and directories.",
          .usageLine = "cp [OPTIONS] SOURCE... DEST",
          .options = CpOptions, .run = &runCp, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "cut",       .briefDescription = "Extract fields or characters from lines.",
          .usageLine = "cut [OPTIONS] [FILE...]",
          .options = CutOptions, .run = &runCut, .acceptsFileArgs = true, .fileArgsRepeatable = true,
          .systemProgram = KnowsOnlyLongHelp },
        { .name = "date",      .briefDescription = "Print or format the current date and time.",
          .usageLine = "date [OPTIONS]",
          .options = DateOptions,
          .run = &runDate,
          .systemProgram = SystemProgram { .dataBeginnings = "-+", .operandsWould = "set the clock with it" } },
        { .name = "dirname",   .briefDescription = "Strip last component from pathname.",
          .usageLine = "dirname PATH",
          .options = {}, .run = &runDirname, .acceptsFileArgs = true, .fileArgsRepeatable = false },
        { .name = "echo",      .briefDescription = "Write arguments to standard output.",
          .usageLine = "echo [OPTIONS] [STRING...]",
          .options = EchoOptions, .run = &runEcho },
        { .name = "find",      .briefDescription = "Search for files in directory hierarchies.",
          .usageLine = "find [PATH...] [EXPRESSION]",
          .options = {}, .run = &runFind, .acceptsFileArgs = true, .fileArgsRepeatable = true,
          .systemProgram = SystemProgram { .dataSigns = "!(),", .refuses = &refusesFind } },
        { .name = "grep",      .briefDescription = "Search for patterns in files.",
          .usageLine = "grep [OPTIONS] PATTERN [FILE...]",
          .options = {}, .run = &runGrep, .acceptsFileArgs = true, .fileArgsRepeatable = true,
          .systemProgram = SystemProgram { .refuses = &refusesGrep } },
        { .name = "head",      .briefDescription = "Output the first lines of files.",
          .usageLine = "head [OPTIONS] [FILE...]",
          .options = HeadOptions, .run = &runHead, .acceptsFileArgs = true, .fileArgsRepeatable = true,
          .systemProgram = SystemProgram { .dataBeginnings = "-+" } },
        { .name = "hostname",  .briefDescription = "Print the system hostname.",
          .usageLine = "hostname",
          .run = &runHostname },
        { .name = "kill",      .briefDescription = "Send signals to processes or jobs.",
          .usageLine = "kill [-SIGNAL] PID|%JOB ...",
          .run = &runKill },
        { .name = "ln",        .briefDescription = "Create hard or symbolic links.",
          .usageLine = "ln [OPTIONS] TARGET [LINK_NAME] | ln [OPTIONS] TARGET... DIRECTORY",
          .options = LnOptions, .run = &runLn, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "ls",        .briefDescription = "List the names in directories, one on each line.",
          .usageLine = "ls [PATH...]",
          .options = {}, .run = &runLs, .acceptsFileArgs = true, .fileArgsRepeatable = true,
          .systemProgram = SystemProgram {} },
        { .name = "mkdir",     .briefDescription = "Create directories.",
          .usageLine = "mkdir [OPTIONS] DIRECTORY...",
          .options = MkdirOptions, .run = &runMkdir, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "mktemp",    .briefDescription = "Create a temporary file or directory.",
          .usageLine = "mktemp [OPTIONS]",
          .options = MktempOptions,
          .run = &runMktemp },
        { .name = "mv",        .briefDescription = "Move or rename files and directories.",
          .usageLine = "mv [OPTIONS] SOURCE... DEST",
          .options = MvOptions, .run = &runMv, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "nproc",    .briefDescription = "Print the number of available processing units.",
          .usageLine = "nproc [OPTIONS]",
          .options = NprocOptions,
          .run = &runNproc },
        { .name = "pgrep",     .briefDescription = "Print PIDs of processes matched by name or command-line pattern.",
          .usageLine = "pgrep [OPTIONS] PATTERN",
          .options = PgrepOptions,
          .positionalQuery = { .queryTag = "process-names", .description = "Process name pattern",
                               .overrideFlag = "-f", .overrideQueryTag = "process-command-lines" },
          .run = &runPgrep },
        { .name = "pidof",     .briefDescription = "Print PIDs of running processes matching program names.",
          .usageLine = "pidof [OPTIONS] PROGRAM...",
          .options = PidofOptions,
          .positionalQuery = { .queryTag = "process-names", .description = "Program name", .repeatable = true },
          .run = &runPidof },
        { .name = "pkill",     .briefDescription = "Send signals to processes matched by name or command-line pattern.",
          .usageLine = "pkill [OPTIONS] [-SIGNAL] PATTERN",
          .options = PkillOptions,
          .positionalQuery = { .queryTag = "process-names", .description = "Process name pattern",
                               .overrideFlag = "-f", .overrideQueryTag = "process-command-lines" },
          .run = &runPkill },
        { .name = "ps",        .briefDescription = "List all processes.",
          .usageLine = "ps",
          .options = {}, .run = &runPs,
          .systemProgram = SystemProgram { .operands = SystemProgram::Operands::None,
                                            .plainWords = SystemProgram::PlainWords::Options } },
        { .name = "pwd",      .briefDescription = "Print the current working directory.",
          .usageLine = "pwd",
          .options = {},
          .run = &runPwd },
        { .name = "read",      .briefDescription = "Pass on one line of the input and leave the rest.",
          .usageLine = "read",
          .options = {}, .run = &runRead },
        { .name = "realpath",  .briefDescription = "Resolve path to absolute canonical form.",
          .usageLine = "realpath PATH...",
          .options = {}, .run = &runRealpath, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "rm",        .briefDescription = "Remove files and directories.",
          .usageLine = "rm [OPTIONS] FILE...",
          .options = RmOptions, .run = &runRm, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "sleep",     .briefDescription = "Pause execution for a specified duration.",
          .usageLine = "sleep DURATION",
          .run = &runSleep },
        { .name = "sort",      .briefDescription = "Sort lines of text.",
          .usageLine = "sort [OPTIONS] [FILE...]",
          .options = SortOptions, .run = &runSort, .acceptsFileArgs = true, .fileArgsRepeatable = true,
          .systemProgram = SystemProgram { .shortHelp = SystemProgram::ShortHelp::Unknown,
                                            .dataBeginnings = "-+" } },
        { .name = "tail",      .briefDescription = "Output the last lines of files.",
          .usageLine = "tail [OPTIONS] [FILE...]",
          .options = TailOptions, .run = &runTail, .acceptsFileArgs = true, .fileArgsRepeatable = true,
          .systemProgram = SystemProgram { .dataBeginnings = "-+" } },
        { .name = "tee",       .briefDescription = "Read stdin, write to stdout and files.",
          .usageLine = "tee [OPTIONS] [FILE...]",
          .options = TeeOptions, .run = &runTee, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "timeout",   .briefDescription = "Run a command with a time limit.",
          .usageLine = "timeout [OPTIONS] DURATION COMMAND [ARG...]",
          .run = &runTimeout, .spawnsChild = true, .programOf = &timeout::programOf },
        { .name = "touch",     .briefDescription = "Create files or update timestamps.",
          .usageLine = "touch [OPTIONS] FILE...",
          .options = TouchOptions, .run = &runTouch, .acceptsFileArgs = true, .fileArgsRepeatable = true },
        { .name = "tr",        .briefDescription = "Translate or delete characters.",
          .usageLine = "tr [OPTIONS] SET1 [SET2]",
          .options = TrOptions, .run = &runTr,
          .systemProgram = SystemProgram { .operands = SystemProgram::Operands::BehindFirst,
                                            .shortHelp = SystemProgram::ShortHelp::Unknown } },
        { .name = "uname",     .briefDescription = "Print system information.",
          .usageLine = "uname [OPTIONS]",
          .options = UnameOptions,
          .run = &runUname,
          .systemProgram = KnowsOnlyLongHelp },
        { .name = "uniq",      .briefDescription = "Filter adjacent duplicate lines.",
          .usageLine = "uniq [OPTIONS] [FILE]",
          .options = UniqOptions, .run = &runUniq, .acceptsFileArgs = true, .fileArgsRepeatable = true,
          .systemProgram = SystemProgram { .shortHelp = SystemProgram::ShortHelp::Unknown,
                                            .dataBeginnings = "-+" } },
        { .name = "wc",        .briefDescription = "Count lines, words, and characters.",
          .usageLine = "wc [OPTIONS] [FILE...]",
          .options = WcOptions, .run = &runWc, .acceptsFileArgs = true, .fileArgsRepeatable = true,
          .systemProgram = KnowsOnlyLongHelp },
        { .name = "which",     .briefDescription = "Locate executables in the PATH.",
          .usageLine = "which [OPTIONS] PROGRAM...",
          .options = WhichOptions,
          .positionalQuery = { .queryTag = "path-commands", .description = "Program name", .repeatable = true },
          .run = &runWhich },
        { .name = "whoami",    .briefDescription = "Print the current username.",
          .usageLine = "whoami",
          .run = &runWhoami },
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

namespace
{
    /// Says why a value that looks like an option was none, since whoever wrote the command may have meant
    /// one.
    /// @param context Where to say it.
    /// @param arguments The command's name, then its arguments.
    void noteDataThatLooksLikeAnOption(Context& context, std::span<CommandWord const> arguments)
    {
        auto const word = std::ranges::find_if(arguments.subspan(1), [](CommandWord const& each) {
            return each.origin != WordOrigin::Written && each.text.size() > 1 && each.text.starts_with('-');
        });
        if (word != arguments.end())
            context.error(
                std::format("{}: '{}' comes from a value, so it is no option; to pass options{}, write {}",
                            arguments.front().text,
                            word->text,
                            word->origin == WordOrigin::Split ? " from $(…)" : "",
                            word->howToPassAsOption()));
    }
} // namespace

int runCommand(CommandDescription const& command, Context& context, std::span<CommandWord const> arguments)
{
    auto const exitCode = command.run(context, arguments);
    if (context.wroteError)
    {
        // What stands behind the name of another program is no word of this command.
        auto const ofProgram =
            command.programOf != nullptr ? command.programOf(arguments.subspan(1)).size() : std::size_t { 0 };
        noteDataThatLooksLikeAnOption(context, arguments.first(arguments.size() - ofProgram));
    }
    return context.written == platform::WriteResult::Stopped ? StoppedExitCode : exitCode;
}

} // namespace endo::commands
