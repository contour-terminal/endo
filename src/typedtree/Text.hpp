// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include <typedtree/Tree.hpp>

/// @file Text.hpp
/// The text form of a typed tree. docs/internals/typed-tree.md describes it under "Text form".

namespace endo::typedtree
{

/// Why a text is not the text form of a valid tree.
struct TextError
{
    std::string message; ///< What is wrong.
    uint32_t line {};    ///< The line it is wrong at, counted from 1.
    uint32_t column {};  ///< The column it is wrong at, counted from 1 in Unicode characters.
};

/// Writes a tree. Trees that differ only in how types, locals and marks are numbered, or in the order of
/// `captures`, `notChecked` and the entries within the types, built-ins, imports and commands of `uses`,
/// give the same text. The modules of `uses` keep the order the tree has them in, that of the `import` lines.
/// @param tree A tree in which validate() finds nothing. It is not changed.
/// @return The text form, ending with a line feed.
[[nodiscard]] std::string toText(Tree const& tree);

/// Numbers the marks as the text form does: a node before its children, in the order of the text. So a mark
/// has one number, whether the tree was built or read. Marks that no node of the tree has are dropped.
/// @param tree A tree in which validate() finds nothing. Nothing else in it changes.
void numberMarks(Tree& tree);

/// Reads and validates a tree.
///
/// Reading stops at the first place that breaks the form. If there is none, every rule that validate() finds
/// broken is reported, at the expression it names or else at line 1, column 1.
///
/// The numbers of locals, bindings and marks are kept. Types get the ids that the tree gives them.
///
/// @param text The text, in UTF-8.
/// @return The tree, or one or more errors.
[[nodiscard]] std::expected<Tree, std::vector<TextError>> fromText(std::string_view text);

} // namespace endo::typedtree
