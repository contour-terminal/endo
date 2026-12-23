// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstdint>
#include <ranges>
#include <utility>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptLine.hpp>

namespace endo::frontend::syntax
{

namespace
{
    /// @return A pasted text without its last line break. The shell takes that off, but not the first half of
    /// it.
    [[nodiscard]] std::string withoutHalfBreak(std::string source)
    {
        if (source.ends_with('\r'))
            source.pop_back();
        return source;
    }
} // namespace

ParsedLine parseLine(std::string source, WordScope const& scope, Diagnostics& diagnostics, Joiner joiner)
{
    return Parser { withoutHalfBreak(std::move(source)), scope, diagnostics }.parseLine(joiner);
}

FirstPart parseFirstPart(std::string source, WordScope const& scope, Diagnostics& diagnostics, Joiner joiner)
{
    return Parser { withoutHalfBreak(std::move(source)), scope, diagnostics }.parseFirstPart(joiner);
}

std::string_view textFrom(std::string_view source, SourceRange const& place)
{
    for ([[maybe_unused]] auto const line: std::views::iota(uint32_t { 1 }, std::max(place.line, 1U)))
        source.remove_prefix(std::min(source.find('\n'), source.size() - 1) + 1);
    auto column = uint32_t { 1 };
    while (!source.empty() && source.front() != '\n' && column < place.column)
    {
        source.remove_prefix(std::max(firstCharacterOf(source).length, std::size_t { 1 }));
        ++column;
    }
    return source;
}

std::string sourceFrom(std::string_view source, SourceRange const& place)
{
    // A tab in front would count as one in the indentation, so it is a blank as well.
    auto result = std::string {};
    auto const text = textFrom(source, place);
    auto const offset = source.size() - text.size();
    result.reserve(place.line + place.column + text.size());
    result.append(std::max(place.line, 1U) - 1, '\n').append(std::max(place.column, 1U) - 1, ' ');
    result += text;
    // The texts of here-documents in front of the place are read already, also where they stand behind it.
    // The operators in front of it are looked for in the source as it was, not in the blanks.
    if (!source.substr(0, offset).contains("<<"))
        return result;
    return withoutHereTexts(source, result, place.line, offset);
}

} // namespace endo::frontend::syntax
