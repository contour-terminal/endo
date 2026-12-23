// SPDX-License-Identifier: Apache-2.0

/// @file Script.cpp
/// @brief The commands that the prompt of today's shell has versions of its own of.

#include <core/Utils.hpp>
#include <core/platform/PathUtils.hpp>
#include <core/platform/PlatformError.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <commands/Commands.hpp>
#include <commands/InlineArgParser.hpp>
#include <commands/Rendering.hpp>
#include <commands/Table.hpp>
#include <platform/DirectoryListing.hpp>
#include <platform/ProgramSearch.hpp>

namespace endo::commands
{

namespace
{
    /// What a command that has a namesake among the programs of the system says about an argument it does not
    /// know. Most users mean the program then.
    [[nodiscard]] std::string refusal(std::string_view command, std::string_view argument)
    {
        return std::format("{0}: unknown {1} '{2}'; to run the {0} of the system, write \"{0}\" in quotes",
                           command,
                           argument.starts_with('-') ? "option" : "argument",
                           argument);
    }

    /// Outputs the help text that the table describes.
    [[nodiscard]] int showHelp(Context& context, std::string_view command)
    {
        return renderHelp(context, generateInlineHelp(*findCommand(command)));
    }

    /// Reads the arguments of a command without options, except for help.
    /// @return The operands, or nothing for help; or the first option, which it does not know.
    [[nodiscard]] std::expected<std::optional<std::vector<std::string>>, std::string> parseOperands(
        std::span<std::string const> arguments)
    {
        auto const options = arguments.subspan(1) | std::views::take_while([](std::string const& argument) {
                                 return argument != "--";
                             });
        for (auto const& argument: options)
            if (argument.starts_with('-') && argument.size() > 1 && argument != "-h" && argument != "--help")
                return std::unexpected(argument);
        return operandsUnlessHelp(arguments);
    }
} // namespace

// ---------------------------------------------------------------------------
// ls
// ---------------------------------------------------------------------------

int runLs(Context& context, std::span<std::string const> arguments)
{
    auto operands = parseOperands(arguments);
    if (!operands)
    {
        context.error(refusal("ls", operands.error()));
        return 1;
    }
    if (!*operands)
        return showHelp(context, "ls");
    if ((*operands)->empty())
        (*operands)->emplace_back(".");

    auto exitCode = 0;
    auto const fail = [&](std::string_view path, std::string_view reason) {
        context.error(std::format("ls: {}: {}", path, reason));
        exitCode = 1;
    };
    for (auto const& path: **operands)
    {
        auto output = std::string {};
        if (context.files.isDirectory(path))
        {
            auto const entries = platform::listByName(context.files, path);
            if (!entries)
            {
                fail(path, entries.error());
                continue;
            }
            for (auto const& [name, entry]: *entries)
                (output += name) += '\n';
        }
        else if (context.files.exists(path) || context.files.isSymlink(path))
        {
            output = path + '\n';
        }
        else
        {
            fail(path, "No such file or directory");
        }
        if (!context.write(output))
            break;
    }
    return exitCode;
}

// ---------------------------------------------------------------------------
// ps
// ---------------------------------------------------------------------------

int runPs(Context& context, std::span<std::string const> arguments)
{
    auto const operands = parseOperands(arguments);
    if (operands && !*operands)
        return showHelp(context, "ps");
    if (!operands || !(*operands)->empty())
    {
        context.error(refusal("ps", operands ? (*operands)->front() : operands.error()));
        return 1;
    }

    constexpr auto Columns = std::size_t { 6 };
    using Row = std::array<std::string, Columns>;
    auto rows = std::vector<Row> { Row { "PID", "PPID", "USER", "%CPU", "MEM", "COMMAND" } };
    for (auto const& process: context.processList.listProcesses())
    {
        auto command = process.command;
        // One line for each process.
        std::ranges::replace(command, '\n', ' ');
        rows.push_back(Row { std::to_string(process.pid),
                             std::to_string(process.ppid),
                             process.user,
                             std::format("{:.1f}", process.cpuPercent),
                             std::format("{}K", process.memKb),
                             std::move(command) });
    }
    auto widths = std::array<std::size_t, Columns> {};
    for (auto const& row: rows)
        for (auto&& [width, text]: std::views::zip(widths, row))
            width = std::max(width, text.size());

    auto output = std::string {};
    for (auto const& [pid, parent, user, cpu, memory, command]: rows)
        output += std::format("{:>{}} {:>{}} {:<{}} {:>{}} {:>{}} {}\n",
                              pid,
                              widths[0],
                              parent,
                              widths[1],
                              user,
                              widths[2],
                              cpu,
                              widths[3],
                              memory,
                              widths[4],
                              command);
    std::ignore = context.write(output);
    return 0;
}

// ---------------------------------------------------------------------------
// which
// ---------------------------------------------------------------------------

int runWhich(Context& context, std::span<std::string const> arguments)
{
    auto const parsed = parseInlineArgs(arguments, findCommand("which")->options);
    auto const& names = parsed.positionalArgs;
    // The parser takes an option that it does not know for an operand.
    auto const beforeMarker = names | std::views::take(parsed.endOfOptionsAt.value_or(names.size()));
    auto const unknown =
        std::ranges::find_if(beforeMarker, [](std::string const& name) { return name.starts_with('-'); });
    if (unknown != beforeMarker.end())
    {
        context.error(refusal("which", *unknown));
        return 1;
    }
    if (parsed.helpRequested || names.empty())
        return showHelp(context, "which");
    if (parsed.hasFlag("-i"))
        context.error("which: --read-alias: aliases not yet implemented");

    auto exitCode = 0;
    for (auto const& name: names)
    {
        auto output = std::string {};
        if (auto const first = platform::findProgram(context.environment, context.files, name))
        {
            auto const path = core::platform::normalizePath(*first);
            output = path + '\n';
            if (parsed.hasFlag("-a"))
            {
                // A path stands only for itself. For a name, the first one is among all.
                auto const all = platform::searchPath(
                    context.environment, context.files, name, platform::SearchExtent::All);
                if (std::ranges::contains(all, path))
                    output = core::joinHumanReadable(all, "\n") + '\n';
            }
        }
        else
        {
            context.error(
                std::format("which: no {} in ({})", name, context.environment.get("PATH").value_or("")));
            exitCode = 1;
        }
        if (!context.write(output))
            break;
    }
    return exitCode;
}

// ---------------------------------------------------------------------------
// read
// ---------------------------------------------------------------------------

int runRead(Context& context, std::span<std::string const> arguments)
{
    auto const operands = parseOperands(arguments);
    if (!operands)
    {
        context.error(std::format("read: unknown option '{}'", operands.error()));
        return 1;
    }
    if (!*operands)
        return showHelp(context, "read");
    if (!(*operands)->empty())
    {
        context.error(
            std::format("read: cannot set '{}': it passes the line on instead, as in `let line = (& read)?`",
                        (*operands)->front()));
        return 1;
    }

    auto const line = readSingleLine(context.input, context.stop);
    if (!line)
        return exitCodeOf(line.error());
    std::ignore = context.write(*line);
    // The end of the input is the only way in which there is no line at all.
    return line->empty() ? 1 : 0;
}

// ---------------------------------------------------------------------------
// cd
// ---------------------------------------------------------------------------

int runCd(Context& context, std::span<std::string const> arguments)
{
    auto const fail = [&context](std::string_view reason) {
        context.error(std::format("cd: {}", reason));
        return 1;
    };

    auto const operands = parseOperands(arguments);
    if (!operands)
        return fail(std::format("unknown option '{}'", operands.error()));
    if (!*operands)
        return showHelp(context, "cd");
    if ((*operands)->size() > 1)
        return fail("too many arguments");
    if (context.variablesToChange == nullptr)
        return fail("the directory cannot be changed here");
    auto& variables = *context.variablesToChange;

    auto target = std::string {};
    if ((*operands)->empty())
    {
        auto const home = context.system.homeDirectory({}, variables);
        if (!home)
            return fail("HOME not set");
        target = *home;
    }
    else if (target = (*operands)->front(); target == "-")
    {
        target = variables.get("OLDPWD").value_or("");
        if (target.empty())
            return fail("OLDPWD not set");
    }

    // The variable first: the directory itself may be gone, and then the system does not know its name.
    auto old = variables.get("PWD").value_or("");
    if (old.empty())
        old = core::platform::normalizePath(context.workingDirectory.currentDirectory());
    if (auto const changed = context.workingDirectory.changeDirectory(target); !changed)
        return fail(std::format("cannot change to '{}': {}", target, toString(changed.error())));

    auto const current = core::platform::normalizePath(context.workingDirectory.currentDirectory());
    for (auto const& [name, value]: { std::pair { "OLDPWD", old }, std::pair { "PWD", current } })
        if (auto const set = variables.setAndExport(name, value); !set)
            return fail(std::format("cannot set {}: {}", name, toString(set.error())));
    return 0;
}

} // namespace endo::commands
