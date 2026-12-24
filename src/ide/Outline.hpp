// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Analysis.hpp>

/// What a file defines, as a tree.
namespace endo::ide
{

/// What an entry of an outline is.
enum class OutlineKind : uint8_t
{
    Module,   ///< An inline module.
    Value,    ///< A value.
    Function, ///< A function.
    Property, ///< Something with a `get`, a `set` or both.
    Record,   ///< A record type.
    Union,    ///< A union type.
    Alias,    ///< Another name for a type, often with a condition.
    Field,    ///< A field of a record.
    Case,     ///< A case of a union.
};

/// Something that a file defines.
struct OutlineEntry
{
    std::string name;                      ///< Its name.
    OutlineKind kind {};                   ///< What it is.
    std::string type;                      ///< Its type; empty if it has none, or if that is not known.
    frontend::SourceRange range;           ///< The whole definition.
    frontend::SourceRange nameRange;       ///< The name in it.
    std::vector<OutlineEntry> children {}; ///< What is defined in it, and for a function those inside of it.
};

/// @param analysis A source.
/// @return What it defines at the top level, in the order of the places.
[[nodiscard]] std::vector<OutlineEntry> outlineOf(frontend::Analysis const& analysis);

/// @param name A name.
/// @param query What somebody has typed to find it.
/// @return Whether the name has the characters of the query in that order, whatever stands between them. Big
///         and small letters are the same.
[[nodiscard]] bool isFoundBy(std::string_view name, std::string_view query);

} // namespace endo::ide
