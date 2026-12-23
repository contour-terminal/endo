// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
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

/// @param folder The folder tests-strict; the build passes it to the tests as ENDO_STRICT_TESTS_DIR.
/// @return Every program in it and below, ordered by name.
[[nodiscard]] inline std::vector<Program> corpus(std::string_view folder)
{
    auto programs = std::vector<Program> {};
    for (auto const& entry: std::filesystem::recursive_directory_iterator { folder })
        if (entry.is_regular_file() && entry.path().extension() == ".endo")
            programs.push_back({ .name = entry.path().lexically_relative(folder).generic_string(),
                                 .source = readFile(entry.path()) });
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
