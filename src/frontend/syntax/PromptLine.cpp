// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <utility>

#include <frontend/Utf8.hpp>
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

std::string sourceFrom(std::string_view source, SourceRange const& place)
{
    auto line = uint32_t { 1 };
    for (auto end = source.find('\n'); line < place.line && end != std::string_view::npos;
         end = source.find('\n'))
    {
        source.remove_prefix(end + 1);
        ++line;
    }
    // A tab in front would count as one in the indentation, so it is a blank as well.
    auto column = uint32_t { 1 };
    while (!source.empty() && column < place.column)
    {
        source.remove_prefix(std::max(firstCharacterOf(source).length, std::size_t { 1 }));
        ++column;
    }
    auto result = std::string {};
    result.reserve(line + column + source.size());
    result.append(line - 1, '\n').append(column - 1, ' ');
    return result += source;
}

} // namespace endo::frontend::syntax
