// SPDX-License-Identifier: Apache-2.0
#include "FormatCommand.hpp"

#include <endo-language/format/SourceFormatter.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <print>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>

#include <format/FormatConfig.hpp>

namespace endo::format
{

namespace
{

    struct FormatOptions
    {
        bool check = false;
        bool diff = false;
        bool toStdout = false;
        bool recursive = false;
        bool isStrict = false; ///< `--engine=isoline`
        std::string configPath;
        std::vector<std::string_view> files;
    };

    FormatOptions parseFormatArgs(std::span<char const* const> args)
    {
        FormatOptions opts;
        for (size_t i = 0; i < args.size(); ++i)
        {
            auto const arg = std::string_view(args[i]);
            if (arg == "--check")
            {
                opts.check = true;
            }
            else if (arg == "--engine=isoline")
            {
                opts.isStrict = true;
            }
            else if (arg == "--diff")
            {
                opts.diff = true;
            }
            else if (arg == "--stdout")
            {
                opts.toStdout = true;
            }
            else if (arg == "--recursive" || arg == "-r")
            {
                opts.recursive = true;
            }
            else if (arg == "--config" && i + 1 < args.size())
            {
                opts.configPath = args[++i];
            }
            else if (arg.starts_with("--config="))
            {
                opts.configPath = std::string(arg.substr(9));
            }
            else if (arg == "-h" || arg == "--help")
            {
                std::print(R"(Usage: endo format [OPTIONS] FILE...

Options:
  --check            Check formatting without modifying files (exit 1 if unformatted)
  --diff             Show diff between original and formatted output
  --stdout           Print formatted output to stdout instead of writing in-place
  --recursive, -r    Recursively find and process all .endo files in directories
  --config PATH      Use a specific .endo-format config file
  --engine=isoline   Format the strict language (only in builds with that engine)
  -h, --help         Show this help message

Arguments can be files or directories. Directories require --recursive.
If no files are specified, reads from stdin.
)");
                std::exit(EXIT_SUCCESS);
            }
            else if (!arg.starts_with('-'))
            {
                opts.files.push_back(arg);
            }
            else
            {
                std::print(stderr, "endo format: unknown option: {}\n", arg);
                std::exit(EXIT_FAILURE);
            }
        }
        return opts;
    }

    /// What ends a line in a file of this system. Text is formatted with '\n'.
#if defined(_WIN32)
    constexpr auto LineEnding = std::string_view { "\r\n" };
#else
    constexpr auto LineEnding = std::string_view { "\n" };
#endif

    /// How often a name for the new content is tried.
    constexpr auto NameAttempts = 100;

    /// @return A text with each occurrence of one string replaced by another.
    [[nodiscard]] std::string replaced(std::string text, std::string_view from, std::string_view to)
    {
        if (from == to)
            return text;
        for (auto at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size()))
            text.replace(at, from.size(), to);
        return text;
    }

    /// Creates an empty file beside another one, so that it can be renamed over that one.
    [[nodiscard]] std::expected<std::filesystem::path, std::string> createBeside(
        core::platform::FileSystem const& files, std::filesystem::path const& target)
    {
        auto failure = std::string {};
        for (auto const attempt: std::views::iota(0, NameAttempts))
        {
            auto name = target;
            name += std::format(".format-{}.tmp", attempt);
            auto const created = files.createNewFile(name);
            if (created)
                return name;
            failure = created.error();
        }
        return std::unexpected { failure };
    }

    /// Replaces the content of a file. On any failure the file stays as it was.
    [[nodiscard]] std::expected<void, std::string> replaceContent(core::platform::FileSystem const& files,
                                                                  std::filesystem::path const& path,
                                                                  std::string_view content)
    {
        // A link stays one: what it points at is replaced.
        auto const target = files.isSymlink(path) ? files.weaklyCanonical(path) : path;
        auto const permissions = files.permissions(target);
        if (!permissions)
            return std::unexpected { permissions.error() };
        if ((*permissions & std::filesystem::perms::owner_write) == std::filesystem::perms::none)
            return std::unexpected { std::string { "the file is read-only" } };
        auto const temporary = createBeside(files, target);
        if (!temporary)
            return std::unexpected { temporary.error() };
        auto const written = files.writeFile(*temporary, content)
                                 .and_then([&] { return files.syncFile(*temporary); })
                                 .and_then([&] { return files.setPermissions(*temporary, *permissions); })
                                 .and_then([&] { return files.replaceFile(*temporary, target); });
        if (!written)
        {
            // The failure to tell is the one above; that of removing is only added.
            auto const removed = files.remove(*temporary);
            if (!removed)
                return std::unexpected { written.error() + "; " + removed.error() };
        }
        return written;
    }

} // namespace

int runFormatCommand(std::span<char const* const> args,
                     core::platform::FileSystem const& files,
                     SourceFormat const& strict)
{
    auto const opts = parseFormatArgs(args);
    if (opts.isStrict && !strict)
    {
        std::print(stderr, "endo format: this build has no formatter for the strict language\n");
        return EXIT_FAILURE;
    }
    // Today's formatter gives back a file that it cannot read as it is.
    auto const format =
        opts.isStrict
            ? strict
            : SourceFormat { [](std::string_view source,
                                std::string_view /*name*/,
                                FormatConfig const& style) -> std::expected<Formatted, std::string> {
                  return Formatted { .text = SourceFormatter::format(std::string { source }, style),
                                     .faults = {} };
              } };

    // Load config
    FormatConfig config;
    if (!opts.configPath.empty())
    {
        auto loaded = FormatConfig::load(opts.configPath);
        if (!loaded)
        {
            std::print(stderr, "endo format: {}\n", loaded.error());
            return EXIT_FAILURE;
        }
        config = *loaded;
    }
    else if (!opts.files.empty())
    {
        auto const dir = std::filesystem::absolute(std::filesystem::path(opts.files[0])).parent_path();
        if (auto found = FormatConfig::findConfigFile(dir))
            config = FormatConfig::load(*found).value_or(FormatConfig {});
    }

    if (opts.files.empty())
    {
        // Read from stdin
        std::ostringstream ss;
        ss << std::cin.rdbuf();
        if (std::cin.bad())
        {
            std::print(stderr, "endo format: cannot read standard input\n");
            return EXIT_FAILURE;
        }
        auto const source = ss.str();
        auto const formatted = format(source, "<stdin>", config);
        if (!formatted)
        {
            std::print(stderr, "{}", formatted.error());
            return EXIT_FAILURE;
        }

        // A mistake of the formatter is told, but the result is good.
        std::print(stderr, "{}", formatted->faults);

        if (opts.check)
            return (formatted->text == source) ? EXIT_SUCCESS : EXIT_FAILURE;

        std::print("{}", formatted->text);
        return EXIT_SUCCESS;
    }

    // Expand directories into .endo file lists
    std::vector<std::string> expandedFiles;
    for (auto const& path: opts.files)
    {
        if (files.isDirectory(path))
        {
            if (!opts.recursive)
            {
                std::print(stderr, "endo format: {}: is a directory (use --recursive)\n", path);
                return EXIT_FAILURE;
            }
            std::error_code ec;
            for (auto const& entry: std::filesystem::recursive_directory_iterator(std::string(path), ec))
                if (!ec && entry.is_regular_file() && entry.path().extension() == ".endo")
                    expandedFiles.emplace_back(entry.path().string());
            if (ec)
            {
                std::print(stderr, "endo format: error reading directory {}: {}\n", path, ec.message());
                return EXIT_FAILURE;
            }
        }
        else
        {
            expandedFiles.emplace_back(path);
        }
    }
    std::ranges::sort(expandedFiles);

    auto anyChanged = false;
    auto anyFailed = false;
    for (auto const& filePath: expandedFiles)
    {
        auto const path = std::filesystem::path(filePath);
        auto const content = files.readFile(path);
        if (!content)
        {
            std::print(stderr, "endo format: cannot read file: {}: {}\n", filePath, content.error());
            anyFailed = true;
            continue;
        }
        auto const source = replaced(*content, LineEnding, "\n");

        auto const result = format(source, filePath, config);
        if (!result)
        {
            std::print(stderr, "{}", result.error());
            anyFailed = true;
            continue;
        }
        // A mistake of the formatter is told, but the result is good.
        std::print(stderr, "{}", result->faults);
        auto const& formatted = result->text;

        if (opts.check)
        {
            if (formatted != source)
            {
                std::print(stderr, "{}: would be reformatted\n", filePath);
                anyChanged = true;
            }
            continue;
        }

        if (opts.diff)
        {
            if (formatted != source)
            {
                std::print("--- {}\n+++ {}\n", filePath, filePath);
                // Simple line-by-line diff output
                std::print("{}", formatted);
            }
            continue;
        }

        if (opts.toStdout)
        {
            std::print("{}", formatted);
            continue;
        }

        // In-place formatting
        if (formatted != source)
        {
            auto const written = replaceContent(files, path, replaced(formatted, "\n", LineEnding));
            if (!written)
            {
                std::print(stderr, "endo format: cannot write file: {}: {}\n", filePath, written.error());
                anyFailed = true;
                continue;
            }
            std::print(stderr, "formatted: {}\n", filePath);
        }
    }

    return (anyFailed || (opts.check && anyChanged)) ? EXIT_FAILURE : EXIT_SUCCESS;
}

} // namespace endo::format
