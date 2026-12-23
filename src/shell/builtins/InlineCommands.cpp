// SPDX-License-Identifier: Apache-2.0
#include <shell/Shell.hpp>
#include <shell/builtins/InlineCommandDescriptor.hpp>
#include <shell/history/RequiredPaths.hpp>

#include <core/platform/SignalHandler.hpp>
#include <core/platform/Types.hpp>
#include <core/tui/GenericSyntaxHighlighter.hpp>
#include <core/tui/Theme.hpp>

#include <algorithm>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <format>
#include <functional>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <commands/InlineArgParser.hpp>
#include <commands/Reader.hpp>
#include <commands/Rendering.hpp>
#include <platform/Process.hpp>
#include <platform/SystemInformation.hpp>

namespace endo
{

commands::Context Shell::commandContext(core::platform::NativeHandle outputFd,
                                        core::platform::NativeHandle inputFd,
                                        std::function<bool()> const& stop)
{
    auto const size = _tty.getSize().value_or(TerminalSize {});
    return commands::Context {
        .files = _fs,
        .workingDirectory = _workingDirectory,
        .environment = _env,
        .variables = _childEnvironmentOverlay,
        .processes = _processManager,
        .processList = *_processProvider,
        .system = platform::nativeSystemInformation(),
        .highlighters = _highlighters,
        .clipboard = *_clipboardWriter,
        .input = inputFd,
        .output = outputFd,
        .errors = _tty.errorFd(),
        .terminal = { .columns = size.cols,
                      .rows = size.rows,
                      .widthInPixels = size.xpixel,
                      .heightInPixels = size.ypixel,
                      .inputIsTerminal = _tty.isTerminal(),
                      .hyperlinks = _hyperlinks,
                      .sixel = [this] { return _sixelCapability->supportsSixel(); } },
        .stop = stop,
        .shell = &_commandHooks,
    };
}

int Shell::runCommand(commands::CommandDescription const& command,
                      CoreVM::CoreStringArray const& args,
                      core::platform::NativeHandle outputFd,
                      core::platform::NativeHandle inputFd)
{
#if defined(__linux__)
    // Here asking takes all pending signals, among them the one for the end of a program. The shell would
    // then wait for that program itself, and the command would never learn how it ended.
    auto const mayAsk = !command.spawnsChild;
#else
    auto const mayAsk = true;
#endif
    auto context = commandContext(outputFd, inputFd, mayAsk ? _stopCommand : _neverStopCommand);
    auto const exitCode = command.run(context, args);
    // A command only asks whether Ctrl-C was pressed. Now that it has ended, the press is dealt with.
    if (exitCode == commands::StoppedExitCode)
        core::platform::SignalHandler::clearPendingSigint();
    if (context.reader && !context.reader->hasEnded() && !_currentProcessGroupPids.empty())
        _pipelineInputLeft = true;
    return exitCode;
}

int Shell::renderMarkdownHelp(core::platform::NativeHandle outputFd, std::string_view markdownContent)
{
    auto context = commandContext(outputFd, _tty.inputFd(), _stopCommand);
    return commands::renderHelp(context, markdownContent);
}

namespace
{
    /// Whether a program may have ended the way it did only because nobody read its output any more.
    [[nodiscard]] bool mayHaveLostItsReader([[maybe_unused]] WaitResult const& result) noexcept
    {
#if defined(_WIN32)
        // There is no signal for it, so any exit code may mean that.
        return true;
#else
        return result.signaled ? result.signal == SIGPIPE : result.exitCode == 128 + SIGPIPE;
#endif
    }
} // namespace

void Shell::finalizePipelineBuiltin(bool lastInChain,
                                    CoreVM::CoreStringArray const& args,
                                    std::string_view programName,
                                    CoreVM::Params& context)
{
    _currentPipelineBuilder.closePipeFdsInParent();

    // Track command for job table
    std::string cmdString(programName);
    for (auto const i: std::views::iota(1uz, args.size()))
    {
        cmdString += ' ';
        cmdString += args.at(i);
    }
    _pipelineCommands.push_back(std::move(cmdString));

    if (lastInChain)
    {
        // Wait for downstream processes to complete
        for (core::platform::ProcessId const processPid: _currentProcessGroupPids)
        {
            auto const waitResult = _processManager.wait(processPid);
            if (waitResult.has_value() && !(_pipelineInputLeft && mayHaveLostItsReader(*waitResult)))
            {
                _exitCode = waitResult->exitCode;
                recordForegroundWait(*waitResult, waitResult->exitCode);
            }
        }
        _currentProcessGroupPids.clear();
        _pipelineInputLeft = false;
        _pipelineCommands.clear();

        // Reclaim terminal control
        auto const setFgResult = _processManager.setForegroundPgrp(_tty.inputFd(), _shellPgid);
        if (!setFgResult)
        {
            // Log failure (debugLog not accessible here, use same pattern as other builtins)
        }
    }

    context.setResult(static_cast<CoreVM::CoreNumber>(_exitCode));
}

// ---------------------------------------------------------------------------
// history
// ---------------------------------------------------------------------------

int Shell::executeInlineHistory(CoreVM::CoreStringArray const& args, core::platform::NativeHandle outputFd)
{
    // Detect whether output goes to a TTY for syntax highlighting.
    bool const outputIsTty = core::platform::isTerminal(outputFd);
    auto const* noColor = std::getenv("NO_COLOR");
    bool const useColor = outputIsTty && (noColor == nullptr || noColor[0] == '\0');

    auto const printNumberedEntries = [&](size_t maxCount) {
        auto const& entries = history.entries();
        auto const start = entries.size() > maxCount ? entries.size() - maxCount : 0uz;
        auto const& theme = core::tui::currentTheme();
        std::string buf;
        for (auto const i: std::views::iota(start, entries.size()))
        {
            buf.clear();
            if (useColor)
            {
                auto [highlights, _] = _highlighters.highlightLine(entries[i], _endoLanguage);
                auto const coloredEntry =
                    core::tui::renderHighlightedLineToString(entries[i], highlights, theme);
                std::format_to(std::back_inserter(buf), "  \033[32m{:>5}\033[m  {}\n", i + 1, coloredEntry);
            }
            else
            {
                std::format_to(std::back_inserter(buf), "  {:>5}  {}\n", i + 1, entries[i]);
            }
            [[maybe_unused]] auto written = core::platform::platformWrite(outputFd, buf.data(), buf.size());
        }
    };

    if (args.size() >= 2)
    {
        std::string_view const subcmd = args.at(1);
        if (subcmd == "-h" || subcmd == "--help")
            return renderMarkdownHelp(outputFd,
                                      "# history\n"
                                      "\n"
                                      "Display or manage command history.\n"
                                      "\n"
                                      "## Usage\n"
                                      "\n"
                                      "`history [N | search PATTERN | clear]`\n"
                                      "\n"
                                      "## Subcommands\n"
                                      "\n"
                                      "| Subcommand | Description |\n"
                                      "|------------|-------------|\n"
                                      "| *(none)* | List all history entries, numbered |\n"
                                      "| `N` | List the last N entries |\n"
                                      "| `search [--cwd] [--no-validate] PATTERN` | Search entries; `--cwd` "
                                      "restricts to the current directory or its ancestors, `--no-validate` "
                                      "skips the required-paths existence filter |\n"
                                      "| `clear` | Clear all history |\n"
                                      "| `-h`, `--help` | Display this help |\n");

        if (subcmd == "clear")
        {
            history.clear();
            return 0;
        }

        if (subcmd == "search")
        {
            // Optional flags may appear before the pattern:
            //   --cwd           restrict to entries whose stored cwd == or is an
            //                   ancestor of the current working directory
            //   --no-validate   skip the required-paths existence filter
            auto cwdOnly = false;
            auto validate = true;
            auto patternIdx = size_t { 2 };
            while (patternIdx < args.size())
            {
                auto const& flag = args.at(patternIdx);
                if (flag == "--cwd")
                {
                    cwdOnly = true;
                    ++patternIdx;
                    continue;
                }
                if (flag == "--no-validate")
                {
                    validate = false;
                    ++patternIdx;
                    continue;
                }
                break;
            }

            if (patternIdx >= args.size())
            {
                error("history: search requires a pattern");
                return 1;
            }

            auto const& pattern = args.at(patternIdx);
            auto options = FuzzySearchOptions {
                .currentCwd = currentDirectoryText(),
                .home = normalizedHomeDirectory(_env),
                .validateRequiredPaths = validate,
                .fs = &_fs,
            };

            // When --cwd is set, filter out entries that aren't exact- or ancestor-CWD matches
            // by computing canonical forms and rejecting others after the fuzzy search.
            auto const currentCwdCanonical = canonicalizeForHistory(options.currentCwd, options.home);
            auto const results = history.searchFuzzy(pattern, 50, options);

            auto const& theme = core::tui::currentTheme();
            std::string buf;
            for (auto const& match: results)
            {
                if (cwdOnly)
                {
                    // Re-check CWD against the original entry to distinguish a boosted-but-not-matching
                    // result from an actual match. `match.entry` is a view into the history entry's
                    // command string, so we need to locate the full entry to inspect its `cwd`.
                    auto const& rich = history.richEntries();
                    auto it =
                        std::ranges::find_if(rich, [&](auto const& e) { return e.command == match.entry; });
                    if (it == rich.end())
                        continue;
                    auto const exact = !it->cwd.empty() && it->cwd == currentCwdCanonical;
                    auto const ancestor = !it->cwd.empty() && it->cwd != currentCwdCanonical
                                          && currentCwdCanonical.starts_with(it->cwd)
                                          && currentCwdCanonical.size() > it->cwd.size()
                                          && currentCwdCanonical[it->cwd.size()] == '/';
                    if (!exact && !ancestor)
                        continue;
                }

                auto const entry = std::string { match.entry };
                buf.clear();
                if (useColor)
                {
                    auto [highlights, _] = _highlighters.highlightLine(entry, _endoLanguage);
                    std::format_to(std::back_inserter(buf),
                                   "{}\n",
                                   core::tui::renderHighlightedLineToString(entry, highlights, theme));
                }
                else
                {
                    std::format_to(std::back_inserter(buf), "{}\n", entry);
                }
                [[maybe_unused]] auto written =
                    core::platform::platformWrite(outputFd, buf.data(), buf.size());
            }
            return 0;
        }

        // Try parsing as count N
        int count = 0;
        auto const [ptr, ec] = std::from_chars(subcmd.data(), subcmd.data() + subcmd.size(), count);
        if (ec == std::errc {} && ptr == subcmd.data() + subcmd.size())
        {
            if (count <= 0)
            {
                error("history: count must be a positive number");
                return 1;
            }
            printNumberedEntries(static_cast<size_t>(count));
            return 0;
        }

        error("history: unknown subcommand '{}'", subcmd);
        return 1;
    }

    printNumberedEntries(history.size());
    return 0;
}

// ---------------------------------------------------------------------------
// source / .
// ---------------------------------------------------------------------------

int Shell::executeInlineSource(CoreVM::CoreStringArray const& args, core::platform::NativeHandle outputFd)
{
    if (args.size() < 2)
    {
        error("{}: filename argument required", args.at(0));
        return 1;
    }

    std::string_view const firstArg = args.at(1);
    if (firstArg == "-h" || firstArg == "--help")
        return renderMarkdownHelp(outputFd,
                                  "# source\n"
                                  "\n"
                                  "Execute a script in the current shell context.\n"
                                  "\n"
                                  "## Usage\n"
                                  "\n"
                                  "`source FILE [ARGS...]`\n"
                                  "``. FILE [ARGS...]``\n"
                                  "\n"
                                  "Reads and executes commands from FILE in the current shell\n"
                                  "environment. Variables, functions, and other state changes\n"
                                  "persist after the script completes.\n"
                                  "\n"
                                  "## Options\n"
                                  "\n"
                                  "| Option | Description |\n"
                                  "|--------|-------------|\n"
                                  "| `-h`, `--help` | Display this help |\n");

    auto const filePath = std::string(firstArg);
    // args[0] = "source"/"."; args[1] = filename; args[2..] = script arguments
    auto scriptArgs = std::vector<std::string>(args.begin() + 2, args.end());
    return executeEndoScript(std::filesystem::path(filePath), scriptArgs);
}

// ---------------------------------------------------------------------------
// set-user-var
// ---------------------------------------------------------------------------

int Shell::executeInlineSetUserVar(CoreVM::CoreStringArray const& args, core::platform::NativeHandle outputFd)
{
    auto const& descriptor = *findInlineBuiltin("set-user-var");
    auto const parsed = commands::parseInlineArgs(args, descriptor.options);
    if (parsed.helpRequested)
        return renderMarkdownHelp(outputFd, generateInlineHelp(descriptor));

    auto const usage = [&](std::string_view reason) {
        error("set-user-var: {}\nusage: {}", reason, descriptor.usageLine);
        return 2;
    };

    if (parsed.positionalArgs.size() != 2)
        return usage("expected a NAME and a VALUE");
    auto const& name = parsed.positionalArgs[0];
    auto const& value = parsed.positionalArgs[1];
    if (name.empty())
        return usage("NAME must not be empty");
    // `=` ends the name in the sequence, and control bytes would end or corrupt the sequence.
    auto const isNameChar = [](char ch) {
        return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_'
               || ch == '.' || ch == '-';
    };
    if (!std::ranges::all_of(name, isNameChar))
        return usage("NAME may only contain letters, digits, '_', '.' and '-'");

    _shellIntegration.setUserVar(name, value);
    return 0;
}

} // namespace endo
