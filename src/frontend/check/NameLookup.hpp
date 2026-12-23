// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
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
    LookupResult result {};           ///< How it ended.
    NameEntry const* entry = nullptr; ///< The meaning, if there is one.
    /// Another meaning, if it is ambiguous. Also a file that is found together with an inline module of the
    /// same name.
    NameEntry const* other = nullptr;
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
    /// @param laterLocals What each block around the current place defines further down; must outlive this
    ///                    object.
    /// @param earlier The names of earlier commands; null if there are none. Must outlive this object.
    NameLookup(NameTable const& builtins,
               NameTable& file,
               std::deque<NameCounts> const& laterLocals,
               NameTable const* earlier);

    /// Continues inside an inline module.
    /// @param module Its names; must outlive this object.
    void enter(NameTable& module);

    /// Continues behind the inline module.
    void leave();

    /// @return The names of the innermost module around the current place, or of the file.
    [[nodiscard]] NameTable& current() const noexcept { return *_frames.back().own; }

    /// Makes the names of a module visible in the current one.
    void open(NameTable const& module);

    /// Makes one name of a module visible in the current one.
    void open(NameTable const& module, std::string_view name);

    /// States that a module was opened whose names are not known.
    void openUnknown() { _frames.back().hasUnknownNames = true; }

    /// @return What is opened in the innermost module around the current place, or in the file. If a module
    ///         without known names is among it, isUnknown() is true.
    [[nodiscard]] NameTable openedNames() const;

    /// Looks for a name.
    ///
    /// The places where it can be defined, from inside to outside; the first one that defines it counts:
    ///
    /// | | Place |
    /// |---|---|
    /// | 1 | the inline modules around the current place, the innermost first, then the file |
    /// | 2 | everything that is opened there, as one place; an error if two modules define the name |
    /// | 3 | the names of earlier commands, at the prompt |
    /// | 4 | the built-in names |
    ///
    /// What the name must be to count, by its form:
    ///
    /// | | Name | What counts |
    /// |---|---|---|
    /// | 1 | `x` in an expression | a value, a case or a type that can be called, in this order |
    /// | 2 | `T` as a type, a case or a module | the same kind |
    /// | 3 | `X.y` | `X` as a value, a module or a type, in this order |
    ///
    /// A value can also be defined further down: in the file, in an inline module around the place, or in a
    /// block around it. Above that definition, in 1 and 3:
    ///
    /// | | Where the name is found | What counts |
    /// |---|---|---|
    /// | 1 | in the file or a function, above the place | what is found |
    /// | 2 | only in what is opened, or in earlier commands | nothing, it is an error |
    /// | 3 | only in the built-in names | what is found |
    ///
    /// The right side of a definition is not above it: in `let x = x`, the second `x` can be an opened one,
    /// also if there is one more definition of `x` further down in the same place. The names of the other
    /// definitions in a `let … and …` without `rec` are always an error there, which the resolver finds.
    ///
    /// A type `Port` that can be called also defines the function `tryPort`, in the same place and with the
    /// same rules as a value, unless a value of that name is there too. It is hidden wherever the type is,
    /// and an error wherever `Port` can be two types.
    ///
    /// In 1, a type that cannot be called, such as a record, does not hide a function. But it hides the types
    /// of its name further out, and is what the result is about if nothing else is found.
    ///
    /// In 3, `y` is a field of the value, or it is looked for in the module and the type of the first place
    /// that defines `X`, and nowhere else. The only exception: if that place has no `y` at all, a built-in
    /// module `X` is asked. A private `y` of an opened module counts as none. So a name never means something
    /// from another file because one's own does not fit.
    /// A value counts for `X` only where a value can stand, not in the name of a type.
    ///
    /// `import Tools.Text` defines `Tools` only for names that start with `Tools.Text`, and it does not
    /// define `Text` in `Tools`: `open Tools` does not make it visible. If `Tools` has an inline module
    /// `Text` too, `Tools.Text.y` is looked for in both, and it is an error if both define it.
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

    /// The kinds of places in the table above find().
    enum class PlaceKind : uint8_t
    {
        Own,
        Opened,
        Earlier,
        Builtin,
    };

    /// Tables that count as one place.
    struct Place
    {
        std::vector<NameTable const*> tables; ///< Its tables.
        Audience audience {};                 ///< Whether their private names count.
        PlaceKind kind {};                    ///< Which place it is.
    };

    [[nodiscard]] std::vector<Place> places() const;
    [[nodiscard]] Place openedPlace(Audience audience) const;
    [[nodiscard]] Lookup findFirst(std::span<std::string_view const> parts,
                                   std::span<NameKind const> kinds) const;
    [[nodiscard]] bool isDefinedLater(std::string_view name) const;
    [[nodiscard]] Lookup findTypeOf(NameEntry const& function) const;
    /// @param audience That of the place of the heads.
    [[nodiscard]] Lookup findMember(std::span<NameEntry const* const> heads,
                                    Audience audience,
                                    std::span<std::string_view const> parts,
                                    std::span<NameKind const> kinds) const;
    [[nodiscard]] Lookup findBelow(NameEntry const& head,
                                   std::span<std::string_view const> parts,
                                   std::span<NameKind const> kinds,
                                   std::size_t used) const;
    [[nodiscard]] Lookup explainMissing(std::string_view name, std::span<NameKind const> kinds) const;
    [[nodiscard]] Audience audienceFor(NameTable const& table) const;

    NameTable const& _builtins;
    NameTable const* _earlier; ///< The names of earlier commands, or null.
    std::deque<NameCounts> const& _laterLocals;
    std::vector<Frame> _frames;
};

/// Where a part of a name stands.
enum class PartPlace : uint8_t
{
    First,  ///< In front.
    Behind, ///< Behind a module. Here a module by its path counts too, see NameEntry::isByPath.
};

/// Considers the names of a table for a misspelt one.
/// @param audience Whether private names count.
/// @param place Where the misspelt one stands.
void considerNames(ClosestName& closest,
                   NameTable const& table,
                   std::span<NameKind const> kinds,
                   Audience audience,
                   PartPlace place);

} // namespace endo::frontend
