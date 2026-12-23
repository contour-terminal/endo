// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <set>
#include <utility>

#include <format/Layouter.hpp>
#include <format/StrictFormatter.hpp>
#include <format/Verification.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/syntax/Parser.hpp>

namespace endo::format
{

namespace syntax = frontend::syntax;

std::expected<Formatted, std::string> formatStrict(std::string_view source,
                                                   std::string_view fileName,
                                                   FormatConfig const& config)
{
    auto diagnostics = frontend::Diagnostics { std::string { fileName } };
    auto const file = syntax::parse(std::string { source }, std::string { fileName }, diagnostics);
    if (diagnostics.hasErrors())
    {
        auto text = std::string {};
        for (auto const& diagnostic: diagnostics.all())
            text += frontend::formatDiagnostic(diagnostic, source);
        return std::unexpected { std::move(text) };
    }

    auto const lines = frontend::SourceLines { std::string { source } };
    return verified(source, fileName, file, [&](std::set<std::size_t> const& kept) {
        return Layouter { lines, file, config, kept }.run();
    });
}

} // namespace endo::format
