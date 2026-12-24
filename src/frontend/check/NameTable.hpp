// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/LocalNames.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Target.hpp>

namespace endo::frontend
{

class NameTable;

/// What a name stands for.
enum class NameKind : uint8_t
{
    Value,  ///< A function, value or property.
    Case,   ///< A case of a union.
    Type,   ///< A type.
    Module, ///< A module.
    Lost,   ///< Unknown because of an error that has been reported.
};

/// Where the names of the cases of a type can be used.
enum class CaseScope : uint8_t
{
    Beside, ///< Where the type can, also without it: `Red` and `Color.Red`.
    InType, ///< Only behind the type: `Prompt.Layout.TwoLine`.
};

/// One meaning of a name.
struct NameEntry
{
    NameKind kind {};                 ///< What it stands for.
    std::string path;                 ///< The name as it can be written everywhere, as in `Text.trim`.
    std::optional<Target> target;     ///< What it refers to; none for a module.
    std::optional<Target> setter;     ///< What an assignment to it refers to, if that is something else.
    syntax::Visibility visibility {}; ///< Where it can be seen.
    /// The members of a module, or the cases of a type, which can be none; null for all others.
    std::shared_ptr<NameTable> inside;
    std::string home;        ///< The origin() of the module that defines it.
    bool isProperty = false; ///< Whether it is a property. A half that is not there cannot be used.
    /// Whether it is a module that is only there because of its longer name, as `Text` in `Tools` with
    /// `import Tools.Text`. The module `Tools` does not define it, so it counts only behind `Tools.`.
    bool isByPath = false;
    TypeForm form {}; ///< Of a type: what it is.
    /// Of a type: what its parameters stand for. For a type of the language they are left out, since it has
    /// none for values.
    std::vector<ParameterKind> parameters;
    CaseScope caseScope {}; ///< Of a type: where its cases can be used.
};

/// @param entry A module or type.
/// @return A text that is the same for each way to reach the same definition, and different for all others.
[[nodiscard]] std::string definitionKey(NameEntry const& entry);

/// @return Whether two meanings are the same definition, however each was reached.
[[nodiscard]] bool isSameDefinition(NameEntry const& left, NameEntry const& right);

/// Which names a search takes into account.
enum class Audience : uint8_t
{
    Public, ///< Those that are not private.
    Module, ///< All.
};

/// @return Whether a search takes a meaning into account.
[[nodiscard]] constexpr bool isVisible(NameEntry const& entry, Audience audience) noexcept
{
    return audience == Audience::Module || entry.visibility != syntax::Visibility::Private;
}

/// Why there is a module.
enum class ModuleReason : uint8_t
{
    Definition, ///< It is defined or imported.
    Path,       ///< It is only a part of a longer name, as `Tools` in `import Tools.Text`.
};

/// What a search in a table found.
struct NameMatch
{
    NameEntry const* entry = nullptr; ///< The first meaning; null if there is none.
    NameEntry const* other = nullptr; ///< Another one of the same kind; null if there is none.
};

/// The names of a module, or those that `open` brings into one.
class NameTable
{
  public:
    /// @param path The module as it can be written everywhere; empty for a file itself.
    explicit NameTable(std::string path = {}): _path { path }, _origin { std::move(path) } {}

    /// @param path The same.
    /// @param origin See origin().
    NameTable(std::string path, std::string origin): _path { std::move(path) }, _origin { std::move(origin) }
    {
    }

    /// Adds a meaning of a name, unless it has the same one already. Of functions, values and cases, two are
    /// kept.
    /// @param name The name.
    /// @param entry The meaning. If its path is empty, it is the name in this module.
    void add(std::string_view name, NameEntry entry);

    /// Adds a value that hides the ones of the same name in front of it.
    void replaceValue(std::string_view name, NameEntry entry);

    /// Replaces all meanings of a name.
    /// @param name The name.
    /// @param entries Its meanings from now on; none takes the name out.
    void assign(std::string_view name, std::vector<NameEntry> entries);

    /// Finds the module `name` in this one, and adds it if it is not there. One that a file defines is
    /// another one than the file of that name, see NameEntry::isByPath.
    [[nodiscard]] NameTable& module(std::string_view name, ModuleReason reason = ModuleReason::Definition);

    /// Adds an imported module, or the names in it if this one has a module of that name. In a module other
    /// than a file, it is one by its path.
    void addModule(std::string_view name, std::shared_ptr<NameTable> const& table);

    /// Puts a module in the place of all modules of that name. Nothing is known about the names that it
    /// lacks, since they can be those of the others.
    void replaceModule(std::string_view name);

    /// Adds a type and its cases, by default also as names of their own. A type `Port` that can be called has
    /// the function `tryPort`, unless there is a value of that name.
    void addType(std::string_view name,
                 TypeRef const& type,
                 ModuleType const& description,
                 CaseScope caseScope = CaseScope::Beside);

    /// @return A table with the same names, whose modules are copies too, so that they can get more names.
    [[nodiscard]] std::shared_ptr<NameTable> copy() const;

    /// Adds all names of another table.
    void addAll(NameTable const& other);

    /// Adds the meanings of one name in another table; with a type its cases.
    void addFrom(NameTable const& other, std::string_view name);

    /// Looks for a name.
    /// @param name The name.
    /// @param kinds What it can stand for; the first of them that there is counts.
    /// @param audience Whether private names count.
    [[nodiscard]] NameMatch find(std::string_view name,
                                 std::span<NameKind const> kinds,
                                 Audience audience) const;

    /// @return The module as it can be written everywhere; empty for a file itself.
    [[nodiscard]] std::string const& path() const noexcept { return _path; }

    /// @return Where the module is defined. It is the same for one file that is imported under two names.
    [[nodiscard]] std::string const& origin() const noexcept { return _origin; }

    /// @return All names, each with its meanings.
    [[nodiscard]] auto const& all() const noexcept { return _entries; }

    /// @return The names that a file defines in this module further down.
    [[nodiscard]] NameCounts& later() noexcept { return _later; }

    [[nodiscard]] NameCounts const& later() const noexcept { return _later; }

    /// @return Whether the module is there only because of the names in it, see ModuleReason::Path.
    [[nodiscard]] bool isOnlyPath() const noexcept { return _isOnlyPath; }

    /// States that nothing is known about the names, because the module could not be loaded.
    void setUnknown() noexcept { _isUnknown = true; }

    /// @return Whether nothing is known about the names.
    [[nodiscard]] bool isUnknown() const noexcept { return _isUnknown; }

  private:
    [[nodiscard]] std::string pathOf(std::string_view name) const;
    [[nodiscard]] NameTable* findModule(std::string_view name, bool isByPath) const;

    std::string _path;
    std::string _origin;
    std::map<std::string, std::vector<NameEntry>, std::less<>> _entries;
    /// The modules and types in `_entries`, by name and definitionKey(), since one name can have many.
    std::set<std::pair<std::string, std::string>> _containers;
    NameCounts _later;
    bool _isUnknown = false;
    bool _isOnlyPath = false;
};

/// @return Whether a meaning is the function `tryPort` of a type.
[[nodiscard]] bool isTryFunction(NameEntry const& entry);

/// @param type The name of a type.
/// @return The name of the function that converts to it if its condition holds, `tryPort` for `Port`. Empty
///         if there can be none.
[[nodiscard]] std::string tryNameOf(std::string_view type);

/// Where a name such as `Inner.x` belongs.
struct NamePlace
{
    NameTable& table;      ///< The names of the module in front of it.
    std::string_view name; ///< The part behind the last dot.
};

/// Finds, or adds, the modules in front of a name.
/// @param root Where the first part belongs.
/// @param path The name.
/// @param reason Why these modules are there.
[[nodiscard]] NamePlace placeOf(NameTable& root,
                                std::string_view path,
                                ModuleReason reason = ModuleReason::Definition);

/// @param declaration A type.
/// @return What other files can know about it.
[[nodiscard]] ModuleType describe(syntax::TypeDecl const& declaration);

/// @param function A function or value of the library.
/// @return Whether a program can name it. All others are only for calls that the lowering makes, or the
///         checker of the prompt.
[[nodiscard]] bool isForPrograms(CatalogueFunction const& function) noexcept;

/// @param catalogue The built-in functions and types.
/// @return Their names, and those that are part of the language.
[[nodiscard]] NameTable namesOf(Catalogue const& catalogue);

/// @param interface A module or session. Of a session, there is at most one with each written name.
/// @param path How the importing file calls it.
/// @return Its names.
[[nodiscard]] std::shared_ptr<NameTable> namesOf(ModuleInterface const& interface, std::string path);

} // namespace endo::frontend
