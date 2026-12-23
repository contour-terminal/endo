// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <filesystem>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/syntax/TestCorpus.hpp>

/// The lines that people type, in testdata/prompt-lines.txt. The start of that file describes its form.
namespace endo::frontend::testing
{

/// A line, and what it is.
struct CorpusLine
{
    std::string text;     ///< The line, or several lines of one input.
    std::string expected; ///< What it is, such as `command ; value`; empty if the file does not say it.
    std::string scope;    ///< What earlier commands have defined, such as `let x = 1`; often empty.
};

/// What stands between two parts, two definitions or two expectations.
inline constexpr auto PartDivider = std::string_view { " ; " };

/// @param text What follows a mark at the start of a line.
/// @return It without the blank that divides it from the mark.
[[nodiscard]] constexpr std::string_view behindMark(std::string_view text) noexcept
{
    return text.starts_with(' ') ? text.substr(1) : text;
}

/// @param source The text of such a file.
/// @return Its lines, in order.
[[nodiscard]] inline std::vector<CorpusLine> parsePromptLines(std::string_view source)
{
    auto lines = std::vector<CorpusLine> {};
    auto scope = std::string {};
    for (auto const part: source | std::views::split('\n'))
    {
        auto line = std::string_view { part };
        if (line.ends_with('\r')) // a checkout on Windows
            line.remove_suffix(1);
        if (line.starts_with("with:"))
            scope = behindMark(line.substr(5));
        else if (line.starts_with(">>") && !lines.empty())
            lines.back().text.append("\n").append(behindMark(line.substr(2)));
        else if (line.starts_with('>'))
            lines.push_back({ .text = std::string { behindMark(line.substr(1)) },
                              .expected = {},
                              .scope = std::exchange(scope, {}) });
        else if (line.starts_with("=>") && !lines.empty())
            lines.back().expected = behindMark(line.substr(2));
    }
    return lines;
}

/// @param file The path of such a file.
/// @return Its lines, in order; none if it cannot be read.
[[nodiscard]] inline std::vector<CorpusLine> readPromptLines(std::filesystem::path const& file)
{
    return parsePromptLines(syntax::testing::readFile(file));
}

} // namespace endo::frontend::testing
