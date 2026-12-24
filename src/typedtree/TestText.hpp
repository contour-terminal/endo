// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <typedtree/Text.hpp>

/// @file TestText.hpp
/// Shortcuts for tests of the text form.

namespace endo::typedtree::test
{

/// The trees in testdata/. Next to each stands the source it belongs to.
constexpr auto GoldenFiles = std::to_array<std::string_view>({
    "inc",
    "Geometry",
    "shapes",
    "loops",
    "cleanup",
    "clauses",
    "records",
    "gcd",
    "fizzbuzz",
    "add",
    "build",
    "recent",
    "version",
    "upper",
});

/// @return The bytes of a file.
inline std::string readFile(std::string const& path)
{
    auto file = std::ifstream { path, std::ios::binary };
    return { std::istreambuf_iterator<char> { file }, std::istreambuf_iterator<char> {} };
}

/// Reads one of the trees in testdata/. Defined in Text_test.cpp, so that the header needs no compile
/// definition of its own.
/// @param name A name out of GoldenFiles.
/// @return The bytes of its tree.
std::string readGolden(std::string_view name);

/// @return A text with every occurrence of something replaced.
inline std::string replaced(std::string_view text, std::string_view what, std::string_view with)
{
    auto result = std::string {};
    auto at = text.find(what);
    while (at != std::string_view::npos)
    {
        result += text.substr(0, at);
        result += with;
        text.remove_prefix(at + what.size());
        at = text.find(what);
    }
    return result.append(text);
}

/// @return What is wrong with a text; empty for the text of a valid tree.
inline std::vector<TextError> errorsOf(std::string_view text)
{
    auto const tree = fromText(text);
    return tree ? std::vector<TextError> {} : tree.error();
}

/// A tree in text form around the part that a test is about, which gets a line of its own.
struct TextAround
{
    static constexpr auto Line = uint32_t { 2 }; ///< The line of that part.

    /// Types 0 to 6 are `i64`, `(fun 0 0)`, `unit`, `str`, `f64`, `f32` and `bool`.
    std::string types = "(0 i64) (1 (fun 0 0)) (2 unit) (3 str) (4 f64) (5 f32) (6 bool)";
    std::string uses;

    /// @return A script with a function `f` whose parameter is local 0, an i64.
    [[nodiscard]] std::string body(std::string_view expression) const
    {
        return start()
            .append(
                R"( (function 0 "f" (type 1) (arity 1) (generics) (params (0 "x" 0)) (captures) (notChecked))")
            .append("\n")
            .append(expression)
            .append("\n) (main (notChecked) (cleanup)))");
    }

    /// @return A script whose only statement is a match on an expression that stands on its own line.
    [[nodiscard]] std::string statement(std::string_view expression, std::string_view type) const
    {
        return start()
            .append(" (main (notChecked) (cleanup) (match 2 @1:1-1:2\n")
            .append(expression)
            .append("\n(arm (wildcard ")
            .append(type)
            .append(" @1:1-1:2) (unit 2 @1:1-1:2)))))");
    }

    /// @return A script with declarations on a line of their own.
    [[nodiscard]] std::string declarations(std::string_view text) const
    {
        return start().append("\n").append(text).append("\n(main (notChecked) (cleanup)))");
    }

    /// @return A script with a list of types and nothing else.
    [[nodiscard]] static std::string onlyTypes(std::string_view entries)
    {
        return std::string { "(tree 3 \"t.endo\" script (types\n" }.append(entries).append(
            "\n) (uses) (main (notChecked) (cleanup)))");
    }

    /// @return A script with these entries in `uses` and nothing else.
    [[nodiscard]] std::string onlyUses(std::string_view entries) const
    {
        return TextAround { .types = types, .uses = std::string { "\n" }.append(entries).append("\n") }
            .declarations("");
    }

  private:
    [[nodiscard]] std::string start() const
    {
        return std::string { "(tree 3 \"t.endo\" script (types " }
            .append(types)
            .append(") (uses")
            .append(uses)
            .append(")");
    }
};

} // namespace endo::typedtree::test
