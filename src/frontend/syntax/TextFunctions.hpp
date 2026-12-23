// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <string_view>

namespace endo::frontend::syntax
{

/// The functions of the library that take one text, or any value, and whose names are those of no built-in
/// command. For them, a word such as `https://…` or `./a` behind the name is most likely a text without
/// quotes, and not the argument of a command without its `&`. Someone can have a program with such a name, so
/// if more words follow, the hint shows both. Sorted by name; a test compares them with the library.
inline constexpr auto TextFunctions = std::to_array<std::string_view>({
    "bytes",
    "codepoints",
    "fetch",
    "graphemes",
    "lines",
    "markdown",
    "print",
    "println",
    "toLower",
    "toText",
    "toUpper",
    "trim",
});

} // namespace endo::frontend::syntax
