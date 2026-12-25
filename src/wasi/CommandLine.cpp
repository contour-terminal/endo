// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <utility>

#include <platform/WasmProgram.hpp>
#include <wasi/CommandLine.hpp>

namespace endo::wasi
{

namespace
{
    using isoline::cli::OptionKind;
    using isoline::cli::VerbArguments;
    using isoline::cli::VerbOptionRow;

    constexpr auto HelpOptions = std::to_array<std::string_view>({ "--help", "-h" });

    /// What Isoline reads as the standard input. Here it is the name of a file, as for every other command.
    constexpr auto StandardInput = std::string_view { "-" };

    /// Takes the first of @p words.
    [[nodiscard]] std::optional<std::string_view> takeWord(std::span<char const* const>& words)
    {
        if (words.empty())
            return std::nullopt;
        auto const word = std::string_view { words.front() };
        words = words.subspan(1);
        return word;
    }

    /// The option that is called @p name, with its dashes, or null.
    [[nodiscard]] VerbOptionRow const* findOption(std::string_view name)
    {
        if (!name.starts_with("--"))
            return nullptr;
        auto const options = std::span { GrantOptions };
        auto const found = std::ranges::find(
            options, name.substr(2), [](auto const option) { return isoline::cli::rowOf(option).name; });
        return found == options.end() ? nullptr : &isoline::cli::rowOf(*found);
    }

    /// Reads one option, and its value from @p words if it is a word of its own.
    [[nodiscard]] std::expected<void, std::string> readOption(std::string_view word,
                                                              std::span<char const* const>& words,
                                                              VerbArguments& arguments)
    {
        auto const equals = word.find('=');
        auto const name = word.substr(0, equals);
        auto const* const row = findOption(name);
        if (row == nullptr)
            return std::unexpected(std::format("unknown option '{}'", name));
        auto value =
            equals == std::string_view::npos ? std::nullopt : std::optional { word.substr(equals + 1) };
        auto const index = static_cast<std::size_t>(row->option);
        if (row->kind == OptionKind::Flag)
        {
            if (value)
                return std::unexpected(std::format("{} takes no value", name));
            arguments.options[index] = "";
            return {};
        }
        if (!value)
            value = takeWord(words);
        if (!value)
            return std::unexpected(std::format("{} needs a value: {}", name, row->placeholder));
        if (row->kind == OptionKind::Repeated)
            arguments.repeated[index].emplace_back(*value);
        else
            arguments.options[index] = *value;
        return {};
    }
} // namespace

std::expected<Request, std::string> parseCommandLine(std::span<char const* const> words)
{
    auto const verb = takeWord(words);
    if (!verb || std::ranges::contains(HelpOptions, *verb))
        return ShowHelp {};
    if (*verb != platform::WasmRunVerb)
        return std::unexpected(std::format("unknown command '{}'", *verb));

    auto result = RunFile {};
    auto file = takeWord(words);
    while (file && file->starts_with('-') && *file != StandardInput)
    {
        if (std::ranges::contains(HelpOptions, *file))
            return ShowHelp {};
        auto const isLast = *file == platform::EndOfWasmOptions;
        if (!isLast)
            if (auto const read = readOption(*file, words, result.arguments); !read)
                return std::unexpected(read.error());
        file = takeWord(words);
        if (isLast)
            break;
    }
    if (!file || file->empty())
        return std::unexpected("there is no file to run");
    result.arguments.input = *file == StandardInput ? "./-" : std::string { *file };
    result.arguments.trailing.assign(words.begin(), words.end());
    return result;
}

std::string helpText()
{
    auto text =
        std::string { "Usage: endo wasm run [OPTION...] FILE [ARGUMENT...]\n"
                      "\n"
                      "Runs a WebAssembly file: a component for WASI 0.3, or a module without imports. The "
                      "shell does the\n"
                      "same without any option for a command that is such a file, as in ./tool.wasm\n"
                      "\n"
                      "A program gets its arguments, the standard streams, the time and random numbers. "
                      "Files, environment\n"
                      "variables and the network need an option in front of the file:\n"
                      "\n" };
    for (auto const option: GrantOptions)
    {
        auto const& row = isoline::cli::rowOf(option);
        text += std::format("  --{}{}{}\n      {}\n",
                            row.name,
                            row.placeholder.empty() ? "" : " ",
                            row.placeholder,
                            row.help);
    }
    text += "  -h, --help\n      Shows this text.\n";
    return text;
}

} // namespace endo::wasi
