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

std::string sourceFrom(std::string_view source, SourceRange const& place)
{
    auto const whole = source;
    auto result = std::string {};
    result.reserve(source.size());
    auto line = uint32_t { 1 };
    auto column = uint32_t { 1 };
    while (!source.empty() && std::pair { line, column } < std::pair { place.line, place.column })
    {
        auto const character = source.front();
        auto const length = std::max(firstCharacterOf(source).length, std::size_t { 1 });
        source.remove_prefix(length);
        if (character == '\n')
        {
            result += character;
            ++line;
            column = 1;
            continue;
        }
        // A tab in front would count as one in the indentation, so it is a blank as well.
        result += character == '\r' && source.starts_with('\n') ? '\r' : ' ';
        ++column;
    }
    result += source;
    // The texts of here-documents in front of the place are read already, also where they stand behind it.
    // The operators in front of it are looked for in the source as it was, not in the blanks.
    return withoutHereTexts(whole, result, place.line, whole.size() - source.size());
}

} // namespace endo::frontend::syntax
