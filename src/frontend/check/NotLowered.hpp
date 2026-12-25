// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string_view>

/// What the lowering does not handle yet. It is an error to use it, so that no tree is ever wrong.
namespace endo::frontend
{

/// What the message for such a construct starts with. All other messages of the lowering are errors of the
/// program.
inline constexpr auto NotLoweredPrefix = std::string_view { "not supported yet: " };

/// The names of what is not handled yet: each is one use of something that is handled otherwise.
namespace not_lowered
{
    inline constexpr auto TryToMake = std::string_view { "'try' in front of the name of a type" };
    inline constexpr auto ValuesOfType =
        std::string_view { "a type with these values, above its declaration or with others than it has," };
    /// The tree names what the file itself closes by its number at the top level.
    inline constexpr auto LentPlace = std::string_view { "lending this for a change" };
    inline constexpr auto UseOfParts =
        std::string_view { "'let use' that takes a value apart at the top level" };
    inline constexpr auto ModuleUse = std::string_view { "'let use' at the top level of a module" };
    inline constexpr auto RecursiveValues = std::string_view { "'let rec' of a value that is no 'fun'" };
    inline constexpr auto BuiltinTypes = std::string_view { "this built-in type" };
    /// These are limits that stay.
    inline constexpr auto LargeTypes = std::string_view { "a type that is made of so many others" };
    inline constexpr auto LargePatterns = std::string_view { "a 'let' that takes apart more than 64 names" };
    inline constexpr auto Copies =
        std::string_view { "copies of a generic function inside a function for so many types" };
} // namespace not_lowered

} // namespace endo::frontend
