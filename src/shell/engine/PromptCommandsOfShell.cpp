// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/PromptCommandsOfShell.hpp>
#include <shell/history/RequiredPaths.hpp>
#include <shell/ui/PromptCommandHelp.hpp>

#include <core/platform/PathUtils.hpp>
#include <core/tui/Theme.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <tuple>

#include <commands/InlineArgParser.hpp>
#include <commands/SystemText.hpp>
#include <runtime/ValueDisplay.hpp>

namespace endo::engine
{

using commands::CommandError;
using commands::OutputPlace;
using commands::PromptRequest;

namespace
{
    constexpr auto NotAvailable = std::int64_t { 126 };

    /// How many lines `history search` shows at most.
    constexpr auto MostMatches = std::size_t { 50 };

    std::unexpected<CommandError> failure(std::string message, std::int64_t code = EXIT_FAILURE)
    {
        return std::unexpected { CommandError { .code = code,
                                                .message = commands::toValidUtf8(std::move(message)) } };
    }

    /// Whether @p directory is @p place or in it; both as the history stores them.
    bool isIn(std::string_view directory, std::string_view place)
    {
        return !place.empty() && directory.starts_with(place)
               && (directory.size() == place.size() || directory[place.size()] == '/');
    }

    /// A table of two columns as text, as today's shell prints it.
    std::string plainTable(runtime::Table const& table)
    {
        auto lines = std::vector<std::pair<std::string, std::string>> {
            { table.columns.front().name, table.columns.back().name },
        };
        for (auto const& row: table.rows)
            lines.emplace_back(row.cells.front(), row.cells.back());
        auto const widthOf = [&](auto column) {
            return std::ranges::max(lines | std::views::transform(column)
                                    | std::views::transform([](auto const& cell) { return cell.size(); }));
        };
        auto const first = widthOf([](auto const& line) { return line.first; });
        auto const second = widthOf([](auto const& line) { return line.second; });
        auto text = std::string {};
        for (auto const& line: lines)
            std::format_to(
                std::back_inserter(text), "{:<{}}  {:<{}}\n", line.first, first, line.second, second);
        return text;
    }

    /// The working directory as the history stores it; empty if it was deleted.
    std::string storedDirectory(core::platform::WorkingDirectory const& directory, std::string const& home)
    {
        return commands::currentDirectory(directory)
            .transform([&](std::filesystem::path const& path) {
                return canonicalizeForHistory(core::platform::normalizePath(path), home);
            })
            .value_or(std::string {});
    }
} // namespace

std::expected<std::string, CommandError> PromptCommandsOfShell::run(PromptRequest request,
                                                                    std::span<std::string const> arguments,
                                                                    OutputPlace place)
{
    switch (request)
    {
        case PromptRequest::History: return history(arguments, place);
        case PromptRequest::Bind: return bind(arguments, place);
        case PromptRequest::DirectoryConfig:
            return _parts.directoryConfig
                       ? _parts.directoryConfig(arguments)
                       : Result { failure("dirconfig: there are no directory configs here", NotAvailable) };
        case PromptRequest::Source: return source(arguments.front());
    }
    return failure("there is no such command", NotAvailable);
}

void PromptCommandsOfShell::setUserVariable(std::string_view name, std::string_view value)
{
    _parts.integration.setUserVar(name, value);
}

PromptCommandsOfShell::Result PromptCommandsOfShell::history(std::span<std::string const> arguments,
                                                             OutputPlace place)
{
    if (arguments.empty())
        return lastLines(_parts.history.size(), place);
    auto const& what = arguments.front();
    if (what == "-h" || what == "--help")
        return help(PromptHistoryHelp, place);
    if (what == "clear")
    {
        _parts.history.clear();
        return std::string {};
    }
    if (what == "search")
        return searchHistory(arguments.subspan(1), place);
    auto const count = commands::parseNumber(what);
    if (!count)
        return failure(std::format("history: unknown subcommand '{}'", what));
    if (*count <= 0)
        return failure("history: count must be a positive number");
    return lastLines(static_cast<std::size_t>(*count), place);
}

PromptCommandsOfShell::Result PromptCommandsOfShell::searchHistory(std::span<std::string const> arguments,
                                                                   OutputPlace place)
{
    // Options only stand in front of the pattern.
    auto const pattern = std::ranges::find_if(
        arguments, [](auto const& argument) { return argument != "--cwd" && argument != "--no-validate"; });
    if (pattern == arguments.end())
        return failure("history: search requires a pattern");
    auto const options = std::ranges::subrange { arguments.begin(), pattern };
    auto const isLocal = std::ranges::contains(options, "--cwd");

    auto const home = normalizedHomeDirectory(_parts.environment);
    auto const directory = commands::currentDirectory(_parts.workingDirectory);
    auto const& lines = _parts.history.richEntries();
    auto text = std::string {};
    for (auto const& match: _parts.history.searchFuzzy(
             *pattern,
             MostMatches,
             { .currentCwd = directory ? core::platform::normalizePath(*directory) : std::string {},
               .home = home,
               .validateRequiredPaths = !std::ranges::contains(options, "--no-validate"),
               .fs = &_parts.files }))
    {
        if (isLocal)
        {
            auto const line = std::ranges::find(lines, match.entry, &HistoryEntry::command);
            if (line == lines.end() || !isIn(storedDirectory(_parts.workingDirectory, home), line->cwd))
                continue;
        }
        auto const line = std::string { match.entry };
        text += (hasColors(place) ? colored(line) : line) + "\n";
    }
    return text;
}

std::string PromptCommandsOfShell::lastLines(std::size_t count, OutputPlace place) const
{
    auto const& lines = _parts.history.entries();
    auto text = std::string {};
    for (auto const index: std::views::iota(lines.size() - std::min(count, lines.size()), lines.size()))
    {
        if (hasColors(place))
            std::format_to(
                std::back_inserter(text), "  \033[32m{:>5}\033[m  {}\n", index + 1, colored(lines[index]));
        else
            std::format_to(std::back_inserter(text), "  {:>5}  {}\n", index + 1, lines[index]);
    }
    return text;
}

std::string PromptCommandsOfShell::colored(std::string const& line) const
{
    auto const highlights = _parts.highlighters.highlightLine(line, _parts.language).first;
    return core::tui::renderHighlightedLineToString(line, highlights, core::tui::currentTheme());
}

bool PromptCommandsOfShell::hasColors(OutputPlace place) const
{
    return place == OutputPlace::Terminal && _parts.environment.get("NO_COLOR").value_or("").empty();
}

PromptCommandsOfShell::Result PromptCommandsOfShell::bind(std::span<std::string const> arguments,
                                                          OutputPlace place)
{
    if (arguments.empty() || arguments.front() == "-l" || arguments.front() == "--list")
        return listBindings(place);
    auto const& first = arguments.front();
    if (first == "-h" || first == "--help")
        return help(PromptBindHelp, place);
    if (first == "--reset")
    {
        _parts.bindings = core::tui::KeyBindings::defaults();
        return std::string {};
    }
    auto const isRemoving = first == "-r" || first == "--remove";
    if (arguments.size() < 2)
        return failure(isRemoving ? "bind: -r requires a key argument"
                                  : "bind: requires key and action arguments\n"
                                    "Usage: bind <key> <action>\n"
                                    "Run 'bind --help' for more information.");
    auto const& key = isRemoving ? arguments[1] : first;
    auto const chord = core::tui::KeyChord::parse(key);
    if (!chord)
        return failure(std::format("bind: invalid key chord: {}", key));
    if (isRemoving)
    {
        _parts.bindings.unbind(*chord);
        return std::string {};
    }
    auto const action = core::tui::parseEditAction(arguments[1]);
    if (!action)
        return failure(std::format("bind: unknown action: {}\nRun 'bind --help' to see available actions.",
                                   arguments[1]));
    _parts.bindings.bind(*chord, *action);
    return std::string {};
}

PromptCommandsOfShell::Result PromptCommandsOfShell::listBindings(OutputPlace place) const
{
    auto table = runtime::Table { .columns = { { .name = "key" }, { .name = "action" } }, .rows = {} };
    for (auto const& [chord, action]: _parts.bindings.bindings())
        table.rows.push_back(
            { .cells = { chord.toString(), std::string { core::tui::editActionToString(action) } } });
    if (table.rows.empty())
        return std::string { "[]\n" };
    if (place != OutputPlace::Terminal || _parts.display == nullptr)
        return plainTable(table);
    // Nobody is there to read the rest if it cannot be written.
    std::ignore = _parts.display->table(table);
    return std::string {};
}

PromptCommandsOfShell::Result PromptCommandsOfShell::source(std::string const& file)
{
    auto path = commands::toSystemPath(file);
    if (path && path->is_relative())
    {
        auto const directory = commands::currentDirectory(_parts.workingDirectory);
        if (!directory)
            return failure(std::format("source: {}", directory.error()));
        path = *directory / *path;
    }
    if (!path || !_parts.files.isRegularFile(*path))
        return failure(std::format("source: there is no file '{}'", file));
    _sources.push_back(*std::move(path));
    return std::string {};
}

PromptCommandsOfShell::Result PromptCommandsOfShell::help(std::string_view markdown, OutputPlace place) const
{
    if (place != OutputPlace::Terminal || _parts.display == nullptr)
        return std::format("{}\n", markdown);
    std::ignore = _parts.display->markdown(markdown);
    return std::string {};
}

bool keepLine(History& history,
              std::string const& line,
              core::platform::WorkingDirectory const& workingDirectory,
              core::Environment const& environment)
{
    constexpr auto Blanks = std::string_view { " \t\r\n" };
    if (line.empty() || Blanks.contains(line.front()))
        return false;
    auto const home = normalizedHomeDirectory(environment);
    auto const directory =
        commands::currentDirectory(workingDirectory)
            .transform([](auto const& path) { return core::platform::normalizePath(path); })
            .value_or(std::string {});
    history.add(line,
                HistoryAddContext {
                    .cwd = canonicalizeForHistory(directory, home),
                    .requiredPaths = collectRequiredPathsFromCommandLine(line, directory, home),
                });
    return true;
}

} // namespace endo::engine
