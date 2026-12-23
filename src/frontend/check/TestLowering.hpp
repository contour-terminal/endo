// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/Inference.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/TestResolver.hpp>
#include <frontend/syntax/Parser.hpp>
#include <typedtree/Text.hpp>
#include <typedtree/Validator.hpp>

/// Helpers for the tests of the lowering.
namespace endo::frontend::testing
{

/// The tree of a source, or everything that was reported.
struct Lowered
{
    std::optional<typedtree::Tree> tree;
    std::vector<Diagnostic> diagnostics;
    bool isChecked = false; ///< Whether the source has no errors before the lowering.
};

/// Parses, resolves, infers and lowers a source.
/// @param source The source.
/// @param name The name of its file.
/// @param kind What kind of file it is.
[[nodiscard]] inline Lowered lowered(std::string_view source,
                                     std::string name = "t.endo",
                                     typedtree::FileKind kind = typedtree::FileKind::Script)
{
    auto diagnostics = Diagnostics { name };
    auto parsed = syntax::parse(std::string { source }, std::move(name), diagnostics);
    auto names = resolve(std::move(parsed), kind, Catalogue::builtIn(), {}, diagnostics);
    auto const file = infer(std::move(names), Catalogue::builtIn(), {}, diagnostics);
    auto result = Lowered {};
    result.isChecked = !diagnostics.hasErrors();
    if (result.isChecked)
        result.tree = lower(file, Catalogue::builtIn(), diagnostics);
    auto const all = diagnostics.all();
    result.diagnostics.assign(all.begin(), all.end());
    return result;
}

/// @return What is wrong with a tree: the rules it breaks, or that its text cannot be read back; empty if
///         nothing is.
[[nodiscard]] inline std::string mistakesOf(typedtree::Tree const& tree)
{
    auto text = std::string {};
    for (auto const& error: typedtree::validate(tree))
        text += error.message + "\n";
    if (!text.empty())
        return text;
    auto const written = typedtree::toText(tree);
    auto const read = typedtree::fromText(written);
    if (!read)
        return std::format("{}:{}: {}",
                           read.error().front().line,
                           read.error().front().column,
                           read.error().front().message);
    return typedtree::toText(*read) == written ? std::string {} : "another text after reading it";
}

/// @return The text form of the tree of a source; or the messages, or what is wrong with the tree.
[[nodiscard]] inline std::string treeOf(std::string_view source,
                                        std::string name = "t.endo",
                                        typedtree::FileKind kind = typedtree::FileKind::Script)
{
    auto const result = lowered(source, std::move(name), kind);
    if (!result.tree)
        return messages(result.diagnostics);
    auto const mistakes = mistakesOf(*result.tree);
    return mistakes.empty() ? typedtree::toText(*result.tree) : mistakes;
}

/// @return The text of a tree without types, ranges and line breaks, from the first function or value on, so
///         that a test shows only the shape: `(function 0 "f" … (arith add (local 0) (int 1)))`.
[[nodiscard]] inline std::string shapeOf(std::string_view source)
{
    auto const text = treeOf(source);
    auto const start =
        std::min({ text.find("\n  (function"), text.find("\n  (value"), text.find("\n  (main") });
    if (start == std::string::npos)
        return text;

    // The words of each form are looked at one by one: a number in front of a range is a type.
    auto words = std::vector<std::string> {};
    auto rest = std::string_view { text }.substr(start);
    auto isText = false;
    auto word = std::string {};
    auto const finish = [&] {
        if (word.starts_with('@'))
        {
            words.pop_back();
            word.erase(0, std::min(word.find(')'), word.size()));
            if (!words.empty())
                words.back() += std::exchange(word, {});
        }
        if (!word.empty())
            words.push_back(std::exchange(word, {}));
    };
    for (auto const character: rest)
    {
        if (character == '"')
            isText = !isText;
        if (!isText && (character == ' ' || character == '\n'))
            finish();
        else
            word += character;
    }
    finish();
    auto shape = std::string {};
    for (auto const& each: words)
        shape += (shape.empty() ? "" : " ") + each;
    return shape;
}

} // namespace endo::frontend::testing
