// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/Inference.hpp>
#include <frontend/check/UnionCases.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Whether an arm can refuse a value that its pattern fits.
enum class ArmGuard : uint8_t
{
    None, ///< It takes every such value.
    When, ///< It has a `when`, so it covers nothing for sure.
};

/// The pattern of an arm.
struct ArmPattern
{
    syntax::Pattern const* pattern = nullptr; ///< The pattern.
    ArmGuard guard {};                        ///< Whether there is a `when`.
};

/// A pattern for values that no arm takes.
struct MissingPattern
{
    std::string text; ///< What is missing; `_` if it can be described no better.
    /// The pattern for a new arm. A case whose name means one of another type here is `_`.
    std::string arm;
};

/// What is wrong with the arms of a `match`.
struct Coverage
{
    std::optional<MissingPattern> missing; ///< None if all values are taken.
    /// The patterns of arms, and the alternatives in the others, that no value gets to, in the order of
    /// their places.
    std::vector<syntax::Pattern const*> unreachable;
};

/// Why arms could not be checked.
enum class CoverageError : uint8_t
{
    TooComplex, ///< It would take too many steps.
};

/// The largest amount of work for one `match`, in patterns that are looked at.
inline constexpr auto MaxCoverageSteps = std::size_t { 100'000 };

/// Finds out which values the arms of a `match` take.
///
/// It works on the matrix of Maranget, "Warnings for pattern matching" (2007): a row for each arm, a column
/// for each place in the value. The matrix is split by the shapes in one column, and each part is
/// looked at in the same way. The paper asks for each arm on its own whether a value gets to it; here one
/// walk answers this for all arms and also finds what is missing, so a long `match` takes time in proportion
/// to its length.
/// @param arms The arms in their order. Their patterns must be sound, see stateOf().
/// @param file The file with them.
/// @param unions The unions of the file.
/// @param excluded The name of a case that the value never is, such as `Ok` in `try`; empty if there is none.
/// @return What is wrong, or why this is not known.
[[nodiscard]] std::expected<Coverage, CoverageError> coverageOf(std::span<ArmPattern const> arms,
                                                                TypedFile const& file,
                                                                UnionCases const& unions,
                                                                std::string_view excluded = {});

} // namespace endo::frontend
