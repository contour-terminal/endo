// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <utility>

#include <frontend/Utf8.hpp>
#include <frontend/syntax/HereDocument.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptLine.hpp>

namespace endo::frontend::syntax
{

ParsedLine parseLine(std::string source, WordScope const& scope, Diagnostics& diagnostics, Joiner joiner)
{
    // Of pasted text, the shell takes off the last line break, but not the first half of it.
    if (source.ends_with('\r'))
        source.pop_back();
    return Parser { std::move(source), scope, diagnostics }.parseLine(joiner);
}

std::string_view textFrom(std::string_view source, SourceRange const& place)
{
    auto line = uint32_t { 1 };
    auto column = uint32_t { 1 };
    while (!source.empty() && std::pair { line, column } < std::pair { place.line, place.column })
    {
        auto const character = source.front();
        auto const length = std::max(firstCharacterOf(source).length, std::size_t { 1 });
        source.remove_prefix(length);
        column = character == '\n' ? 1 : column + 1;
        line += character == '\n' ? 1 : 0;
    }
    return source;
}

std::string sourceFrom(std::string_view source, SourceRange const& place)
{
    auto const text = textFrom(source, place);
    auto front = source.substr(0, source.size() - text.size());
    auto result = std::string {};
    result.reserve(source.size());
    while (!front.empty())
    {
        auto const character = front.front();
        front.remove_prefix(std::max(firstCharacterOf(front).length, std::size_t { 1 }));
        // A tab in front would count as one in the indentation, so it is a blank as well.
        auto const isKept = character == '\n' || (character == '\r' && front.starts_with('\n'));
        result += isKept ? character : ' ';
    }
    result += text;
    // The texts of here-documents in front of the place are read already, also where they stand behind it.
    // The operators in front of it are looked for in the source as it was, not in the blanks.
    return withoutHereTexts(source, result, place.line, source.size() - text.size());
}

} // namespace endo::frontend::syntax
