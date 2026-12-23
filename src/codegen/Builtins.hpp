// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include <typedtree/Tree.hpp>

namespace endo::codegen
{

/// Where a built-in is implemented.
enum class BuiltinHome : uint8_t
{
    /// In runtime.wat. Its implementation takes the arguments in the representation of their declared types,
    /// so a generic one takes boxes. If the built-in has marks, the number of the calling module follows, and
    /// then for each mark its number, or ProvenMark.
    RuntimeModule,
    /// Nowhere: the code generator writes its code where it is called, with the function that a table of
    /// BuiltinRule in Lowering*.cpp has for it. That function knows the types of the arguments, so nothing is
    /// put into a box.
    InPlace,
};

/// Describes a built-in.
struct Builtin
{
    std::string_view name;                      ///< Its name in the catalogue.
    BuiltinHome home;                           ///< Where it is implemented.
    std::string_view import;                    ///< What it is exported as there; empty for InPlace.
    std::span<typedtree::MarkKind const> marks; ///< The marks that a call carries.
};

/// What stands for the number of a mark whose check is to be left out.
inline constexpr auto ProvenMark = int32_t { -1 };

/// Finds a built-in.
/// @param name Its name in the catalogue.
/// @return Its description, or null if there is none.
[[nodiscard]] Builtin const* findBuiltin(std::string_view name) noexcept;

} // namespace endo::codegen
