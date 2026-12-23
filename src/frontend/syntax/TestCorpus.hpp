// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

/// The programs in tests-strict.
namespace endo::frontend::syntax::testing
{

/// A program of the corpus.
struct Program
{
    std::string name;   ///< Its path below the corpus folder, with '/' between the parts.
    std::string source; ///< Its text.
};

/// @return The whole content of a file; empty if it cannot be read.
[[nodiscard]] inline std::string readFile(std::filesystem::path const& path)
{
    auto stream = std::ifstream { path, std::ios::binary };
    return { std::istreambuf_iterator<char> { stream }, std::istreambuf_iterator<char> {} };
}

/// @param source The text of a program of the corpus.
/// @return Whether only endo-test can make something of it: it holds several files, continues another one,
/// uses
///         a folder with modules, or is marked since something that it needs is missing.
[[nodiscard]] inline bool isOnlyForEndoTest(std::string_view source)
{
    return std::ranges::any_of(
        std::array { "\n# aux-file:", "\n# source-file:", "\n# module-path:", "\n# skip:" },
        [&](std::string_view directive) { return source.contains(directive); });
}

/// @param folder The folder tests-strict; the build passes it to the tests as ENDO_STRICT_TESTS_DIR.
/// @return Every program in it and below that is a file of its own, ordered by name; see isOnlyForEndoTest().
[[nodiscard]] inline std::vector<Program> corpus(std::string_view folder)
{
    auto programs = std::vector<Program> {};
    for (auto const& entry: std::filesystem::recursive_directory_iterator { folder })
        if (entry.is_regular_file() && entry.path().extension() == ".endo")
            programs.push_back({ .name = entry.path().lexically_relative(folder).generic_string(),
                                 .source = readFile(entry.path()) });
    std::erase_if(programs, [](Program const& program) { return isOnlyForEndoTest(program.source); });
    std::ranges::sort(programs, {}, &Program::name);
    return programs;
}

/// @return What follows `directive` on each line that begins with it, without the spaces in between.
[[nodiscard]] inline std::vector<std::string> valuesOf(Program const& program, std::string_view directive)
{
    auto values = std::vector<std::string> {};
    for (auto const part: program.source | std::views::split('\n'))
    {
        auto line = std::string_view { part };
        if (line.ends_with('\r')) // a checkout on Windows
            line.remove_suffix(1);
        if (line.starts_with(directive))
            values.emplace_back(
                line.substr(std::min(line.find_first_not_of(' ', directive.size()), line.size())));
    }
    return values;
}

} // namespace endo::frontend::syntax::testing
