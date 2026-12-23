// SPDX-License-Identifier: Apache-2.0
#include <shell/Shell.hpp>
#include <shell/builtins/InlineCommandDescriptor.hpp>

#include <algorithm>
#include <format>
#include <iterator>
#include <vector>

namespace endo
{

// ---------------------------------------------------------------------------
// Option definitions (file-scope — these don't reference Shell members)
// ---------------------------------------------------------------------------

// clang-format off

static constexpr InlineOptionDef ClipOptions[] = {
    { .shortFlag = "-t", .longFlag = "--type", .description = "MIME type of the data (default: text/plain)", .takesValue = true },
    { .shortFlag = "-p", .longFlag = "--primary", .description = "Copy to the primary selection instead of the clipboard" },
};

static constexpr InlineOptionDef RmOptions[] = {
    { .shortFlag = "-r", .longFlag = "--recursive", .description = "Remove directories and their contents recursively" },
    { .shortFlag = "-f", .longFlag = "--force",     .description = "Ignore nonexistent files, never prompt" },
    { .shortFlag = "-i", .longFlag = {},            .description = "Prompt before every removal" },
    { .shortFlag = "-d", .longFlag = "--dir",       .description = "Remove empty directories" },
    { .shortFlag = "-v", .longFlag = "--verbose",   .description = "Explain what is being done" },
};

static constexpr InlineOptionDef MkdirOptions[] = {
    { .shortFlag = "-p", .longFlag = "--parents", .description = "Create parent directories as needed" },
    { .shortFlag = "-v", .longFlag = "--verbose", .description = "Print a message for each created directory" },
};

static constexpr InlineOptionDef CpOptions[] = {
    { .shortFlag = "-r", .longFlag = "--recursive",  .description = "Copy directories recursively" },
    { .shortFlag = "-f", .longFlag = "--force",      .description = "Force overwrite" },
    { .shortFlag = "-n", .longFlag = "--no-clobber", .description = "Do not overwrite existing files" },
    { .shortFlag = "-v", .longFlag = "--verbose",    .description = "Explain what is being done" },
};

static constexpr InlineOptionDef MvOptions[] = {
    { .shortFlag = "-f", .longFlag = "--force",       .description = "Do not prompt before overwriting" },
    { .shortFlag = "-n", .longFlag = "--no-clobber",  .description = "Do not overwrite existing files" },
    { .shortFlag = "-v", .longFlag = "--verbose",     .description = "Explain what is being done" },
    { .shortFlag = "-i", .longFlag = "--interactive", .description = "Prompt before overwrite" },
};

static constexpr InlineOptionDef CalOptions[] = {
    { .shortFlag = "-3", .longFlag = "--three",    .description = "Show previous, current, and next month" },
    { .shortFlag = "-y", .longFlag = "--year",     .description = "Show the entire year" },
    { .shortFlag = "-m", .longFlag = "--monday",   .description = "Start the week on Monday (ISO 8601)" },
    { .shortFlag = "-s", .longFlag = "--sunday",   .description = "Start the week on Sunday" },
    { .shortFlag = "-n", .longFlag = "--no-color", .description = "Disable colorized output even on a terminal" },
};

static constexpr InlineOptionDef DateOptions[] = {
    { .shortFlag = "-u", .longFlag = "--utc",    .description = "Use UTC instead of local time" },
    { .shortFlag = {},   .longFlag = "--epoch",  .description = "Print seconds since Unix epoch" },
    { .shortFlag = {},   .longFlag = "--iso",    .description = "Print in ISO 8601 format" },
    { .shortFlag = "-f", .longFlag = "--format", .description = "Use custom format (strftime)", .takesValue = true },
    { .shortFlag = "-d", .longFlag = "--date",   .description = "Display given date instead of now", .takesValue = true },
};

static constexpr InlineOptionDef UnameOptions[] = {
    { .shortFlag = "-s", .longFlag = {}, .description = "Print kernel name" },
    { .shortFlag = "-n", .longFlag = {}, .description = "Print network node hostname" },
    { .shortFlag = "-r", .longFlag = {}, .description = "Print kernel release" },
    { .shortFlag = "-m", .longFlag = {}, .description = "Print machine hardware name" },
    { .shortFlag = "-a", .longFlag = {}, .description = "Print all information" },
};

static constexpr InlineOptionDef NprocOptions[] = {
    { .shortFlag = {}, .longFlag = "--all",    .description = "Print the number of installed processors" },
    { .shortFlag = {}, .longFlag = "--ignore", .description = "Exclude N processing units", .takesValue = true },
};

static constexpr InlineOptionDef TouchOptions[] = {
    { .shortFlag = "-c", .longFlag = "--no-create", .description = "Do not create files" },
};

static constexpr InlineOptionDef LnOptions[] = {
    { .shortFlag = "-s", .longFlag = {}, .description = "Create symbolic link" },
    { .shortFlag = "-f", .longFlag = {}, .description = "Remove existing destination (incl. dangling symlink)" },
    { .shortFlag = "-n", .longFlag = "--no-dereference",
      .description = "Treat a symlink at the destination as a normal file" },
    { .shortFlag = "-t", .longFlag = "--target-directory",
      .description = "Create all links inside the given directory", .takesValue = true },
    { .shortFlag = "-v", .longFlag = {}, .description = "Explain what is being done" },
};

static constexpr InlineOptionDef MktempOptions[] = {
    { .shortFlag = "-d", .longFlag = {}, .description = "Create a directory instead of a file" },
    { .shortFlag = "-p", .longFlag = {}, .description = "Use DIR as the base directory", .takesValue = true },
};

static constexpr InlineOptionDef PkillOptions[] = {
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

static constexpr InlineOptionDef PgrepOptions[] = {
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

static constexpr InlineOptionDef PidofOptions[] = {
    { .shortFlag = "-s", .longFlag = {}, .description = "Single shot: print at most one PID" },
    { .shortFlag = "-q", .longFlag = {}, .description = "Quiet: no output, exit status only" },
    { .shortFlag = "-S", .longFlag = "--separator", .description = "Separator between printed PIDs", .takesValue = true },
    { .shortFlag = "-d", .longFlag = {}, .description = "Separator between printed PIDs (sysvinit alias)", .takesValue = true },
    { .shortFlag = "-o", .longFlag = {}, .description = "Omit PID[,PID] from the result", .takesValue = true },
};

// clang-format on

namespace
{
    /// Adapts a Shell member implementing a builtin that reads no stdin to
    /// InlineCommandDescriptor::ShellFunction.
    template <int (Shell::*Method)(CoreVM::CoreStringArray const&, core::platform::NativeHandle)>
    int invokeNoStdin(Shell& shell,
                      CoreVM::CoreStringArray const& args,
                      core::platform::NativeHandle outputFd,
                      core::platform::NativeHandle /*stdinFd*/)
    {
        return (shell.*Method)(args, outputFd);
    }

    /// Adapts a Shell member implementing a builtin that reads stdin to
    /// InlineCommandDescriptor::ShellFunction.
    template <int (Shell::*Method)(
        CoreVM::CoreStringArray const&, core::platform::NativeHandle, core::platform::NativeHandle)>
    int invokeWithStdin(Shell& shell,
                        CoreVM::CoreStringArray const& args,
                        core::platform::NativeHandle outputFd,
                        core::platform::NativeHandle stdinFd)
    {
        return (shell.*Method)(args, outputFd, stdinFd);
    }
} // namespace

// ---------------------------------------------------------------------------
// The master descriptor table — defined inside Shell member function
// to access private member function pointers.
// ---------------------------------------------------------------------------

std::span<InlineCommandDescriptor const> Shell::inlineCommandDescriptors()
{
    // clang-format off
    /// The builtins that need the shell itself or have not moved to src/commands yet.
    /// Adding a new one: insert a single entry here + implement the executeInlineXxx function.
    static constexpr InlineCommandDescriptor ShellCommands[] = {
        { { .name = ".",         .briefDescription = "Execute a script in the current shell context.",
          .usageLine = ". FILE [ARGS...]",
          .options = {}, .acceptsFileArgs = true }, &invokeNoStdin<&Shell::executeInlineSource> },
        { { .name = "cal",       .briefDescription = "Display a colorful calendar for a month or year.",
          .usageLine = "cal [OPTIONS] [[MONTH] YEAR]",
          .options = CalOptions }, &invokeNoStdin<&Shell::executeInlineCal> },
        { { .name = "clip",      .briefDescription = "Copy standard input or text to the clipboard via the terminal.",
          .usageLine = "clip [OPTIONS] [TEXT...]",
          .options = ClipOptions }, &invokeWithStdin<&Shell::executeInlineClip> },
        { { .name = "cp",        .briefDescription = "Copy files and directories.",
          .usageLine = "cp [OPTIONS] SOURCE... DEST",
          .options = CpOptions, .acceptsFileArgs = true, .fileArgsRepeatable = true }, &invokeNoStdin<&Shell::executeInlineCp> },
        { { .name = "date",      .briefDescription = "Print or format the current date and time.",
          .usageLine = "date [OPTIONS]",
          .options = DateOptions }, &invokeNoStdin<&Shell::executeInlineDate> },
        { { .name = "dirconfig", .briefDescription = "Manage per-directory configuration.",
          .usageLine = "dirconfig SUBCOMMAND [PATH]" }, &invokeNoStdin<&Shell::executeInlineDirConfig> },
        { { .name = "find",      .briefDescription = "Search for files in directory hierarchies.",
          .usageLine = "find [PATH...] [EXPRESSION]",
          .options = {}, .acceptsFileArgs = true, .fileArgsRepeatable = true }, &invokeNoStdin<&Shell::executeInlineFind> },
        { { .name = "grep",      .briefDescription = "Search for patterns in files.",
          .usageLine = "grep [OPTIONS] PATTERN [FILE...]",
          .options = {}, .acceptsFileArgs = true, .fileArgsRepeatable = true }, &invokeWithStdin<&Shell::executeInlineGrep> },
        { { .name = "history",   .briefDescription = "Display or manage command history.",
          .usageLine = "history [N | search PATTERN | clear]" }, &invokeNoStdin<&Shell::executeInlineHistory> },
        { { .name = "hostname",  .briefDescription = "Print the system hostname.",
          .usageLine = "hostname" }, &invokeNoStdin<&Shell::executeInlineHostname> },
        { { .name = "kill",      .briefDescription = "Send signals to processes or jobs.",
          .usageLine = "kill [-SIGNAL] PID|%JOB ..." }, &invokeNoStdin<&Shell::executeInlineKill> },
        { { .name = "ln",        .briefDescription = "Create hard or symbolic links.",
          .usageLine = "ln [OPTIONS] TARGET [LINK_NAME] | ln [OPTIONS] TARGET... DIRECTORY",
          .options = LnOptions, .acceptsFileArgs = true, .fileArgsRepeatable = true }, &invokeNoStdin<&Shell::executeInlineLn> },
        { { .name = "mkdir",     .briefDescription = "Create directories.",
          .usageLine = "mkdir [OPTIONS] DIRECTORY...",
          .options = MkdirOptions, .acceptsFileArgs = true, .fileArgsRepeatable = true }, &invokeNoStdin<&Shell::executeInlineMkdir> },
        { { .name = "mktemp",    .briefDescription = "Create a temporary file or directory.",
          .usageLine = "mktemp [OPTIONS]",
          .options = MktempOptions }, &invokeNoStdin<&Shell::executeInlineMktemp> },
        { { .name = "mv",        .briefDescription = "Move or rename files and directories.",
          .usageLine = "mv [OPTIONS] SOURCE... DEST",
          .options = MvOptions, .acceptsFileArgs = true, .fileArgsRepeatable = true }, &invokeNoStdin<&Shell::executeInlineMv> },
        { { .name = "nproc",    .briefDescription = "Print the number of available processing units.",
          .usageLine = "nproc [OPTIONS]",
          .options = NprocOptions }, &invokeNoStdin<&Shell::executeInlineNproc> },
        { { .name = "pgrep",     .briefDescription = "Print PIDs of processes matched by name or command-line pattern.",
          .usageLine = "pgrep [OPTIONS] PATTERN",
          .options = PgrepOptions,
          .positionalQuery = { .queryTag = "process-names", .description = "Process name pattern",
                               .overrideFlag = "-f", .overrideQueryTag = "process-command-lines" } }, &invokeNoStdin<&Shell::executeInlinePgrep> },
        { { .name = "pidof",     .briefDescription = "Print PIDs of running processes matching program names.",
          .usageLine = "pidof [OPTIONS] PROGRAM...",
          .options = PidofOptions,
          .positionalQuery = { .queryTag = "process-names", .description = "Program name", .repeatable = true } }, &invokeNoStdin<&Shell::executeInlinePidof> },
        { { .name = "pkill",     .briefDescription = "Send signals to processes matched by name or command-line pattern.",
          .usageLine = "pkill [OPTIONS] [-SIGNAL] PATTERN",
          .options = PkillOptions,
          .positionalQuery = { .queryTag = "process-names", .description = "Process name pattern",
                               .overrideFlag = "-f", .overrideQueryTag = "process-command-lines" } }, &invokeNoStdin<&Shell::executeInlinePkill> },
        { { .name = "pwd",      .briefDescription = "Print the current working directory.",
          .usageLine = "pwd",
          .options = {} }, &invokeNoStdin<&Shell::executeInlinePwd> },
        { { .name = "realpath",  .briefDescription = "Resolve path to absolute canonical form.",
          .usageLine = "realpath PATH...",
          .options = {}, .acceptsFileArgs = true, .fileArgsRepeatable = true }, &invokeNoStdin<&Shell::executeInlineRealpath> },
        { { .name = "rm",        .briefDescription = "Remove files and directories.",
          .usageLine = "rm [OPTIONS] FILE...",
          .options = RmOptions, .acceptsFileArgs = true, .fileArgsRepeatable = true }, &invokeNoStdin<&Shell::executeInlineRm> },
        { { .name = "set-user-var", .briefDescription = "Publish a user variable to the terminal (OSC 1337 SetUserVar).",
          .usageLine = "set-user-var NAME VALUE" }, &invokeNoStdin<&Shell::executeInlineSetUserVar> },
        { { .name = "sleep",     .briefDescription = "Pause execution for a specified duration.",
          .usageLine = "sleep DURATION" }, &invokeNoStdin<&Shell::executeInlineSleep> },
        { { .name = "source",    .briefDescription = "Execute a script in the current shell context.",
          .usageLine = "source FILE [ARGS...]",
          .options = {}, .acceptsFileArgs = true }, &invokeNoStdin<&Shell::executeInlineSource> },
        { { .name = "source-env", .briefDescription = "Import environment from an external script.",
          .usageLine = "source-env SCRIPT [ARGS...]",
          .options = {}, .acceptsFileArgs = true, .fileArgsRepeatable = false }, &invokeNoStdin<&Shell::executeInlineSourceEnv> },
        { { .name = "timeout",   .briefDescription = "Run a command with a time limit.",
          .usageLine = "timeout [OPTIONS] DURATION COMMAND [ARG...]",
          .spawnsChild = true }, &invokeNoStdin<&Shell::executeInlineTimeout> },
        { { .name = "touch",     .briefDescription = "Create files or update timestamps.",
          .usageLine = "touch [OPTIONS] FILE...",
          .options = TouchOptions, .acceptsFileArgs = true, .fileArgsRepeatable = true }, &invokeNoStdin<&Shell::executeInlineTouch> },
        { { .name = "uname",     .briefDescription = "Print system information.",
          .usageLine = "uname [OPTIONS]",
          .options = UnameOptions }, &invokeNoStdin<&Shell::executeInlineUname> },
        { { .name = "whoami",    .briefDescription = "Print the current username.",
          .usageLine = "whoami" }, &invokeNoStdin<&Shell::executeInlineWhoami> },
    };
    // clang-format on

    static auto const table = [] {
        auto all = std::vector(std::begin(ShellCommands), std::end(ShellCommands));
        for (auto const& description: commands::commandTable())
            all.push_back({ description, nullptr });
        // findInlineBuiltin() searches by name.
        std::ranges::sort(all, {}, &InlineCommandDescriptor::name);
        return all;
    }();
    return table;
}

int InlineCommandDescriptor::execute(Shell& shell,
                                     CoreVM::CoreStringArray const& args,
                                     core::platform::NativeHandle outputFd,
                                     core::platform::NativeHandle stdinFd) const
{
    if (shellFunction != nullptr)
        return shellFunction(shell, args, outputFd, stdinFd);
    return shell.runCommand(run, args, outputFd, stdinFd);
}

InlineCommandDescriptor const* Shell::findInlineBuiltin(std::string_view name)
{
    auto const table = inlineCommandDescriptors();
    auto const it = std::ranges::lower_bound(table, name, {}, &InlineCommandDescriptor::name);
    if (it == table.end() || it->name != name)
        return nullptr;
    return &*it;
}

// ---------------------------------------------------------------------------
// Completion spec generation
// ---------------------------------------------------------------------------

CommandSpec specFromInlineDescriptor(InlineCommandDescriptor const& desc)
{
    CommandSpec spec;
    spec.command = std::string(desc.name);
    spec.description = std::string(desc.briefDescription);

    // Convert options
    for (auto const& opt: desc.options)
    {
        OptionDef optDef;
        optDef.longName = std::string(opt.longFlag);
        optDef.shortName = std::string(opt.shortFlag);
        optDef.description = std::string(opt.description);
        optDef.valueKind = opt.takesValue ? OptionValueKind::String : OptionValueKind::None;
        spec.globalOptions.push_back(std::move(optDef));
    }

    // Always add --help
    spec.globalOptions.push_back(
        OptionDef { .longName = "--help", .shortName = "-h", .description = "Show help" });

    // Positional args
    if (!desc.positionalQuery.queryTag.empty())
    {
        auto overrides = std::vector<std::pair<std::string, std::string>> {};
        if (!desc.positionalQuery.overrideFlag.empty())
            overrides.emplace_back(std::string(desc.positionalQuery.overrideFlag),
                                   std::string(desc.positionalQuery.overrideQueryTag));
        spec.positionalArgs.push_back(ArgDef { .kind = ArgKind::DynamicQuery,
                                               .description = std::string(desc.positionalQuery.description),
                                               .queryTag = std::string(desc.positionalQuery.queryTag),
                                               .repeatable = desc.positionalQuery.repeatable,
                                               .optionQueryOverrides = std::move(overrides) });
    }
    else if (desc.acceptsFileArgs)
    {
        spec.positionalArgs.push_back(ArgDef {
            .kind = ArgKind::Path, .description = "File(s)", .repeatable = desc.fileArgsRepeatable });
    }

    return spec;
}

std::vector<CommandSpec> generateBuiltinCompletionSpecs(std::span<InlineCommandDescriptor const> descriptors)
{
    std::vector<CommandSpec> specs;
    specs.reserve(descriptors.size());

    for (auto const& desc: descriptors)
        specs.push_back(specFromInlineDescriptor(desc));

    return specs;
}

// ---------------------------------------------------------------------------
// LSP/completion builtin info generation
// ---------------------------------------------------------------------------

std::vector<BuiltinInfo> inlineBuiltinInfos(std::span<InlineCommandDescriptor const> descriptors)
{
    std::vector<BuiltinInfo> infos;
    infos.reserve(descriptors.size());

    for (auto const& desc: descriptors)
    {
        auto detail = std::format("**{}** -- builtin\n\n{}", desc.name, desc.briefDescription);
        infos.push_back(BuiltinInfo {
            .name = std::string(desc.name),
            .description = "builtin",
            .isProperty = false,
            .detail = std::move(detail),
        });
    }

    return infos;
}

std::unordered_set<std::string> inProcessInlineBuiltinNames(
    std::span<InlineCommandDescriptor const> descriptors)
{
    auto names = std::unordered_set<std::string> {};
    for (auto const& desc: descriptors)
        if (!desc.spawnsChild)
            names.emplace(desc.name);
    return names;
}

} // namespace endo
