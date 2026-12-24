// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/CommandWords.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/RuleParts.hpp>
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
    /// Whether the source has no errors before the lowering, and all its imports are known.
    bool isChecked = false;
};

/// Resolves, infers and lowers a parsed file. Of the rules, only those about words and owners are checked.
/// @param parsed The file.
/// @param diagnostics What was reported when it was parsed.
/// @param kind What kind of file it is.
/// @param imported The modules that it imports.
/// @param catalogue The built-in functions.
[[nodiscard]] inline Lowered loweredFile(syntax::File parsed,
                                         Diagnostics& diagnostics,
                                         typedtree::FileKind kind = typedtree::FileKind::Script,
                                         ModuleExports const& imported = {},
                                         Catalogue const& catalogue = builtInLibrary().catalogue)
{
    auto names = resolve(std::move(parsed), kind, catalogue, imported, diagnostics);
    auto const file = infer(std::move(names), catalogue, imported, diagnostics);
    auto result = Lowered {};
    auto const isKnown = [&](syntax::StmtPtr const& statement) {
        auto const* const import = std::get_if<syntax::ImportStmt>(&statement->node);
        return import == nullptr || imported.contains(import->module.name);
    };
    result.isChecked =
        !diagnostics.hasErrors() && std::ranges::all_of(file.resolved.file.statements, isKnown);
    if (result.isChecked && areWordsCorrect(file.resolved.file, diagnostics))
    {
        auto reports = Reports {};
        auto const ownership = findOwnership({ .file = file,
                                               .catalogue = catalogue,
                                               .imported = imported,
                                               .part = nullptr,
                                               .ownership = nullptr },
                                             reports);
        std::move(reports).moveTo(diagnostics);
        result.tree = lower(file, ownership, catalogue, imported, diagnostics);
        if (diagnostics.hasErrors())
            result.tree.reset();
    }
    auto const all = diagnostics.all();
    result.diagnostics.assign(all.begin(), all.end());
    return result;
}

/// Parses, resolves, infers and lowers a source.
/// @param source The source.
/// @param name The name of its file.
/// @param kind What kind of file it is.
/// @param imported The modules that it imports.
/// @param catalogue The built-in functions.
[[nodiscard]] inline Lowered lowered(std::string_view source,
                                     std::string name = "t.endo",
                                     typedtree::FileKind kind = typedtree::FileKind::Script,
                                     ModuleExports const& imported = {},
                                     Catalogue const& catalogue = builtInLibrary().catalogue)
{
    auto diagnostics = Diagnostics { name };
    auto parsed = syntax::parse(std::string { source }, std::move(name), diagnostics);
    return loweredFile(std::move(parsed), diagnostics, kind, imported, catalogue);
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

/// @return The text form of a tree; or the messages, or what is wrong with the tree.
[[nodiscard]] inline std::string textOf(Lowered const& result)
{
    if (!result.tree)
        return messages(result.diagnostics);
    auto const mistakes = mistakesOf(*result.tree);
    return mistakes.empty() ? typedtree::toText(*result.tree) : mistakes;
}

/// @return The text form of the tree of a source; or the messages, or what is wrong with the tree.
[[nodiscard]] inline std::string treeOf(std::string_view source,
                                        std::string name = "t.endo",
                                        typedtree::FileKind kind = typedtree::FileKind::Script,
                                        ModuleExports const& imported = {},
                                        Catalogue const& catalogue = builtInLibrary().catalogue)
{
    return textOf(lowered(source, std::move(name), kind, imported, catalogue));
}

/// @return The text of a tree without types, ranges and line breaks, from the first function or value on, so
///         that a test shows only the shape: `(function 0 "f" … (arith add (local 0) (int 1)))`.
/// @param text The text form of the tree.
[[nodiscard]] inline std::string shapeOfText(std::string const& text)
{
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
            // The parts of a command have a range but no type.
            if (std::ranges::all_of(words.back(), [](char digit) { return digit >= '0' && digit <= '9'; }))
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

/// @return The same for the tree of a source.
[[nodiscard]] inline std::string shapeOf(std::string_view source)
{
    return shapeOfText(treeOf(source));
}

/// A source, and parts that its tree has.
struct Sample
{
    std::string_view source;
    std::vector<std::string_view> parts; ///< At least one.
};

/// @param samples Some sources.
/// @param textOf Gives the text or shape of the tree of a source.
/// @return Each part that is missing, with the source and what is there instead, and each source without
/// parts,
///         which checks nothing; empty if there is none.
[[nodiscard]] inline std::string missingParts(std::vector<Sample> const& samples,
                                              std::string (*textOf)(std::string_view) = shapeOf)
{
    auto missing = std::string {};
    for (auto const& sample: samples)
    {
        auto const text = textOf(sample.source);
        if (sample.parts.empty())
            missing += std::format("{}\n  has no parts to look for in {}\n", sample.source, text);
        for (auto const part: sample.parts)
            if (!text.contains(part))
                missing += std::format("{}\n  has no {}\n  but {}\n", sample.source, part, text);
    }
    return missing;
}

} // namespace endo::frontend::testing
