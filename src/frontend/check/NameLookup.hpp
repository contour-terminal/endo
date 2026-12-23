// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <vector>

#include <frontend/check/ClosestName.hpp>
#include <frontend/check/NameTable.hpp>

namespace endo::frontend
{

/// How a search for a name ended.
enum class LookupResult : uint8_t
{
    Found,     ///< There is one meaning.
    Missing,   ///< There is none.
    Later,     ///< It is defined further down.
    Private,   ///< It is private in another module.
    Ambiguous, ///< There are several meanings.
    Lost,      ///< Unknown because of an error that has been reported.
};

/// What a search for a name found.
struct Lookup
{
    LookupResult result {};                ///< How it ended.
    NameEntry const* entry = nullptr;      ///< The meaning, if there is one.
    NameEntry const* other = nullptr;      ///< Another meaning, if it is ambiguous.
    std::size_t used = 1;                  ///< The number of parts up to the one that this is about.
    NameTable const* module = nullptr;     ///< Where this part was looked for; null for the first part.
    NameKind container = NameKind::Module; ///< Whether `module` is a module, or a type with its cases.
};

/// Finds what the names outside of functions refer to: those of the file, of its inline modules, of imported
/// and opened modules, and the built-in ones.
class NameLookup
{
  public:
    /// @param builtins The built-in names; must outlive this object.
    /// @param file The names of the file; must outlive this object.
    NameLookup(NameTable const& builtins, NameTable& file);

    /// Continues inside an inline module.
    /// @param module Its names; must outlive this object.
    void enter(NameTable& module);

    /// Continues behind the inline module.
    void leave();

    /// @return The names of the innermost module around the current place, or of the file.
    [[nodiscard]] NameTable& current() noexcept { return *_frames.back().own; }

    /// Makes the names of a module visible in the current one.
    void open(NameTable const& module);

    /// Makes one name of a module visible in the current one.
    void open(NameTable const& module, std::string_view name);

    /// States that a module was opened whose names are not known.
    void openUnknown() { _frames.back().hasUnknownNames = true; }

    /// Looks for a name. The innermost module comes first, in each one its own names before those that it
    /// opens, and the built-in names last.
    /// @param parts The name, split at its dots.
    /// @param kinds What the last part can stand for; the first of them that there is counts. If a value is
    ///              allowed, more parts can follow it: they are fields.
    [[nodiscard]] Lookup find(std::span<std::string_view const> parts, std::span<NameKind const> kinds) const;

    /// Considers all visible names of some kinds for a misspelt one.
    void consider(ClosestName& closest, std::span<NameKind const> kinds) const;

  private:
    /// The file, or an inline module around the current place.
    struct Frame
    {
        NameTable* own; ///< What it defines.
        /// What it opens, apart from `openTables`.
        NameTable opened;
        /// The first modules that are open as a whole. A copy of a large module in each of many inline
        /// modules would take too long.
        std::vector<NameTable const*> openTables;
        std::set<NameTable const*> openModules; ///< All modules that are open as a whole.
        bool hasUnknownNames = false;           ///< Whether it opened a module that is not known.
    };

    /// So many modules are searched one by one; if more are open, their names are copied into one table.
    static constexpr auto MaxOpenTables = std::size_t { 8 };

    [[nodiscard]] static std::optional<Lookup> findOpened(Frame const& frame,
                                                          std::string_view name,
                                                          std::span<NameKind const> kinds,
                                                          Audience audience);
    [[nodiscard]] bool isOwnName(std::string_view name) const;
    [[nodiscard]] Lookup findFirst(std::string_view name, std::span<NameKind const> kinds) const;
    [[nodiscard]] Lookup findBelow(NameEntry const& head,
                                   std::span<std::string_view const> parts,
                                   std::span<NameKind const> kinds) const;
    [[nodiscard]] Audience audienceFor(NameTable const& table) const;

    NameTable const& _builtins;
    std::vector<Frame> _frames;
};

/// Considers the names of a table for a misspelt one.
/// @param audience Whether private names count.
void considerNames(ClosestName& closest,
                   NameTable const& table,
                   std::span<NameKind const> kinds,
                   Audience audience);

} // namespace endo::frontend
