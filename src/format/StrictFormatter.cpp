// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <ranges>
#include <utility>
#include <vector>

#include <format/Layouter.hpp>
#include <format/StrictFormatter.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Printer.hpp>

namespace endo::format
{

namespace
{
    namespace syntax = frontend::syntax;

    /// @return The comments of a file without white space at their ends.
    [[nodiscard]] std::vector<std::string> commentTexts(syntax::File const& file)
    {
        return file.comments | std::views::transform([](syntax::Comment const& comment) {
                   auto text = comment.text;
                   text.erase(text.find_last_not_of(" \t\r\n") + 1);
                   return text;
               })
               | std::ranges::to<std::vector<std::string>>();
    }

    /// @return The messages of a list, as for a terminal.
    [[nodiscard]] std::string messages(frontend::Diagnostics const& diagnostics, std::string_view source)
    {
        auto text = std::string {};
        for (auto const& diagnostic: diagnostics.all())
            text += frontend::formatDiagnostic(diagnostic, source);
        return text;
    }
} // namespace

std::expected<std::string, std::string> formatStrict(std::string_view source,
                                                     std::string_view fileName,
                                                     FormatConfig const& config)
{
    auto diagnostics = frontend::Diagnostics { std::string { fileName } };
    auto const file = syntax::parse(std::string { source }, std::string { fileName }, diagnostics);
    if (diagnostics.hasErrors())
        return std::unexpected { messages(diagnostics, source) };

    auto const lines = frontend::SourceLines { std::string { source } };
    auto text = Layouter { lines, file, config }.run();

    auto again = frontend::Diagnostics { std::string { fileName } };
    auto const result = syntax::parse(text, std::string { fileName }, again);
    if (again.hasErrors() || syntax::print(result) != syntax::print(file)
        || commentTexts(result) != commentTexts(file))
        return std::unexpected { std::string { fileName }
                                 + ": error: formatting would change the program or lose a comment, so the "
                                   "file is left as it is; this is a mistake of endo format\n"
                                 + messages(again, text) };
    return text;
}

} // namespace endo::format
