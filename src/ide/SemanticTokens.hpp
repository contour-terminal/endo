// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <vector>

#include <frontend/Analysis.hpp>

/// What each word of a source is, to show it in colours.
namespace endo::ide
{

/// What a part of a source is.
enum class SemanticKind : uint8_t
{
    Keyword,    ///< A word of the language.
    Operator,   ///< A sign of the language.
    Comment,    ///< A comment.
    String,     ///< A string, or a word of a command.
    Number,     ///< A number, with its unit.
    Variable,   ///< A value.
    Function,   ///< A function, or a program.
    Property,   ///< A property, or a field of a record.
    Type,       ///< A type.
    EnumMember, ///< A case of a union.
    Namespace,  ///< A module.
};

/// What else is known about a part. These are the bits of a set.
enum class SemanticModifier : uint8_t
{
    None = 0b0000,
    Declaration = 0b0001,  ///< The name is defined here.
    Modification = 0b0010, ///< It is assigned to here.
    BuiltIn = 0b0100,      ///< It belongs to the language.
};

/// @return The modifiers of both.
[[nodiscard]] constexpr SemanticModifier operator|(SemanticModifier left, SemanticModifier right) noexcept
{
    return static_cast<SemanticModifier>(static_cast<unsigned>(left) | static_cast<unsigned>(right));
}

/// A part of a source.
struct SemanticToken
{
    frontend::SourceRange range;   ///< Where it stands; never over several lines.
    SemanticKind kind {};          ///< What it is.
    SemanticModifier modifiers {}; ///< What else is known.
};

/// @param analysis A source.
/// @return Its parts, in the order of their places. No two overlap. Brackets and what is not known are not
///         there.
[[nodiscard]] std::vector<SemanticToken> semanticTokensOf(frontend::Analysis const& analysis);

} // namespace endo::ide
