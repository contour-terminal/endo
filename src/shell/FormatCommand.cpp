// SPDX-License-Identifier: Apache-2.0
#include "FormatCommand.hpp"

#include <endo-language/format/SourceFormatter.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <print>
#include <ranges>
#include <sstream>
#include <string>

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
            else if (!arg.starts_with("-"))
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

    std::string readFile(std::filesystem::path const& path)
    {
        std::ifstream file(path);
        if (!file)
            return {};
        std::ostringstream ss;
        ss << file.rdbuf();
        return ss.str();
    }

    bool writeFile(std::filesystem::path const& path, std::string const& content)
    {
        std::ofstream file(path);
        if (!file)
            return false;
        file << content;
        return true;
    }

} // namespace

int runFormatCommand(std::span<char const* const> args, SourceFormat const& strict)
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
        if (std::filesystem::is_directory(path))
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
        auto const source = readFile(path);
        if (source.empty() && !std::filesystem::exists(path))
        {
            std::print(stderr, "endo format: cannot read file: {}\n", filePath);
            return EXIT_FAILURE;
        }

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
            if (!writeFile(path, formatted))
            {
                std::print(stderr, "endo format: cannot write file: {}\n", filePath);
                return EXIT_FAILURE;
            }
            std::print(stderr, "formatted: {}\n", filePath);
        }
    }

    return (anyFailed || (opts.check && anyChanged)) ? EXIT_FAILURE : EXIT_SUCCESS;
}

} // namespace endo::format
