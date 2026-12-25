// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <frontend/check/RuleParts.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Behind what a type mentions itself.
enum class CircleThrough : uint8_t
{
    FunctionArgument, ///< The argument of a function: a program could loop without a visible recursion.
    RefContent,       ///< The content of a `ref`: a value could hold itself, so counting would never free it.
};

/// A type on a circle.
struct TypeOnCircle
{
    syntax::TypeDecl const* type = nullptr; ///< The type.
    std::string through; ///< Its first field or case that leads to a type of the circle; empty for an alias.
};

/// Types that all lead to each other, or one that leads to itself.
struct TypeCircle
{
    std::vector<TypeOnCircle> types;      ///< In the order of the source.
    syntax::TypeDecl const* by = nullptr; ///< The type with the first mention behind what was asked for.
    SourceRange range;                    ///< Where that mention stands.
    /// The type of another module that it depends on, but of which nothing is known since its module has an
    /// error. Nothing if the circle is certain.
    std::optional<TypeRef> unknown;
};

/// The circles in the types of a file.
struct TypeCircles
{
    std::vector<TypeCircle> circles;            ///< Those that go through what was asked for.
    std::vector<syntax::TypeDecl const*> types; ///< All types of the file, a repeated name once.
    bool isComplete = true;                     ///< Whether each name in the types is known.
};

/// Finds the types that lead back to themselves. The types of other modules cannot mention one of the file,
/// but what they do with their parameters counts.
/// @param input The file.
/// @param through What the circle has to go through.
/// @return The circles. They refer to the file.
[[nodiscard]] TypeCircles findTypeCircles(RuleInput const& input, CircleThrough through);

} // namespace endo::frontend
