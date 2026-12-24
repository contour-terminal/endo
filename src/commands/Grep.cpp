// SPDX-License-Identifier: Apache-2.0
#include <core/platform/PathUtils.hpp>
#include <core/platform/SystemInfo.hpp>
#include <core/platform/Types.hpp>

#include <cstdint>
#include <expected>
#include <format>
#include <regex>
#include <span>
#include <string>
#include <string_view>

#include <commands/Commands.hpp>
#include <commands/GrepCommand.hpp>
#include <commands/InputFile.hpp>
#include <commands/Rendering.hpp>
#include <commands/StopCheck.hpp>

namespace endo::commands
{

namespace
{
    constexpr auto GrepHelp =
        std::string_view { "# grep\n"
                           "\n"
                           "Search for patterns in files.\n"
                           "\n"
                           "## Usage\n"
                           "\n"
                           "`grep [OPTIONS] PATTERN [FILE...]`\n"
                           "\n"
                           "## Pattern Selection\n"
                           "\n"
                           "| Option | Description |\n"
                           "|--------|-------------|\n"
                           "| `-e PATTERN` | Use PATTERN for matching (repeatable) |\n"
                           "| `-F` | Interpret PATTERN as fixed strings |\n"
                           "| `-E` | Interpret PATTERN as extended regex (default) |\n"
                           "| `-i` | Ignore case distinctions |\n"
                           "| `-w` | Match whole words only |\n"
                           "| `-x` | Match whole lines only |\n"
                           "\n"
                           "## Output Control\n"
                           "\n"
                           "| Option | Description |\n"
                           "|--------|-------------|\n"
                           "| `-c` | Print count of matching lines |\n"
                           "| `-l` | Print only filenames with matches |\n"
                           "| `-L` | Print only filenames without matches |\n"
                           "| `-n` | Prefix output with line numbers |\n"
                           "| `-H` | Print filename for each match |\n"
                           "| `-h` | Suppress filename prefix |\n"
                           "| `-o` | Print only matching parts |\n"
                           "| `-v` | Invert match (select non-matching lines) |\n"
                           "| `-q` | Quiet mode (no output, exit code only) |\n"
                           "| `-s` | Suppress error messages |\n"
                           "\n"
                           "## Context\n"
                           "\n"
                           "| Option | Description |\n"
                           "|--------|-------------|\n"
                           "| `-A NUM` | Print NUM lines of trailing context |\n"
                           "| `-B NUM` | Print NUM lines of leading context |\n"
                           "| `-C NUM` | Print NUM lines of context (before + after) |\n"
                           "\n"
                           "## File Selection\n"
                           "\n"
                           "| Option | Description |\n"
                           "|--------|-------------|\n"
                           "| `-r` | Recurse into directories |\n"
                           "| `-m NUM` | Stop after NUM matches per file |\n"
                           "| `-I` | Skip binary files |\n"
                           "| `--include=GLOB` | Search only matching files |\n"
                           "| `--exclude=GLOB` | Skip matching files |\n"
                           "| `--exclude-dir=DIR` | Skip matching directories |\n"
                           "| `--color=MODE` | Colorize output (auto/always/never) |\n" };

    /// What to do with a `\r` at the end of a line.
    enum class CarriageReturn : std::uint8_t
    {
        Keep, ///< As for the standard input.
        Drop, ///< As for files.
    };

    /// Searches everything @p reader gives.
    /// @return Nothing, or why reading ended early.
    [[nodiscard]] std::expected<void, ReadError> searchAll(LineReader& reader,
                                                           grep::LineSearch& search,
                                                           StopCheck& stop,
                                                           CarriageReturn carriageReturn)
    {
        while (true)
        {
            if (stop())
                return std::unexpected(ReadError::Stopped);
            auto const line = reader.line();
            if (!line)
                return std::unexpected(line.error());
            if (!*line)
                return {};
            auto text = (*line)->text;
            if (carriageReturn == CarriageReturn::Drop && text.ends_with('\r'))
                text.remove_suffix(1);
            if (!search.add(text))
                return {};
        }
    }
} // namespace

bool refusesGrep(std::span<std::string const> words)
{
    return !grep::parseGrepArgs(words);
}

int runGrep(Context& context, std::span<std::string const> arguments)
{
    auto const parsed = grep::parseGrepArgs(arguments.subspan(1));
    if (!parsed)
    {
        context.error(parsed.error());
        return 2;
    }
    auto const& options = *parsed;
    if (options.showHelp)
        return renderHelp(context, GrepHelp);

    auto const regex = grep::buildRegex(options);
    if (!regex)
    {
        context.error(regex.error());
        return 2;
    }

    // `--color=never` asks for plain output, so it also switches off links. `--color=always` does not switch
    // them on: into a pipe they never go.
    auto const isTerminal = core::platform::isTerminal(context.output);
    auto const useHyperlinks =
        context.terminal.hyperlinks && isTerminal && options.colorMode != grep::ColorMode::Never;
    auto const render = grep::GrepRenderOptions {
        .useColor = options.colorMode == grep::ColorMode::Always
                    || (options.colorMode == grep::ColorMode::Auto && isTerminal),
        .useHyperlinks = useHyperlinks,
        .uriHost = core::platform::cachedHostName(),
        // Resolving the directory costs a system call.
        .baseDirectory =
            useHyperlinks ? core::platform::normalizePath(context.files.currentPath()) : std::string {},
    };
    auto const writer = [&context](std::string_view text) {
        return context.write(text);
    };

    auto stop = StopCheck { context.stop };
    auto hasMatch = false;
    if (options.files.empty() && !options.recursive)
    {
        auto search =
            grep::LineSearch { *regex, options, "(standard input)", options.showFilename(0), render, writer };
        if (auto const searched = searchAll(context.lines(), search, stop, CarriageReturn::Keep); !searched)
        {
            if (searched.error() == ReadError::Stopped)
                return StoppedExitCode;
            if (!options.suppressErrors)
                context.error("grep: (standard input): read error");
            return 2;
        }
        return search.finish() ? 0 : 1;
    }

    auto hasError = false;
    auto const files = grep::collectFiles(
        context.files,
        options,
        [&context](std::string_view text) {
            context.error(text.ends_with('\n') ? text.substr(0, text.size() - 1) : text);
        },
        hasError,
        stop);
    if (stop.isStopped())
        return StoppedExitCode;

    auto const showFilename = options.showFilename(files.size());
    for (auto const& path: files)
    {
        if (options.skipBinary && grep::isBinaryFile(context.files, path))
            continue;
        auto const name = core::platform::normalizePath(path);
        auto const opened = InputFile::open(context, path.string());
        if (!opened)
        {
            if (!options.suppressErrors)
                context.error(std::format("grep: {}: {}", name, opened.error()));
            hasError = true;
            continue;
        }

        auto search = grep::LineSearch { *regex, options, name, showFilename, render, writer };
        if (auto const searched = searchAll((*opened)->lines(), search, stop, CarriageReturn::Drop);
            !searched)
        {
            if (searched.error() == ReadError::Stopped)
                return StoppedExitCode;
            if (!options.suppressErrors)
                context.error(std::format("grep: {}: read error", name));
            hasError = true;
        }
        hasMatch = search.finish() || hasMatch;
        if ((options.quiet && hasMatch) || context.written != platform::WriteResult::Complete)
            break;
    }
    if (hasMatch)
        return 0;
    return hasError ? 2 : 1;
}

} // namespace endo::commands
