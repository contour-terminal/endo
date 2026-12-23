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

/// What a type is.
enum class TypeForm : uint8_t
{
    Other,  ///< One of the language that is none of the others, as `str` or `list`.
    Number, ///< A number type.
    Record, ///< A record.
    Union,  ///< A union.
    Named,  ///< A name for another type, its base; often with a condition.
};

/// @return Whether the name of such a type is also a function that converts to it, `f64 n` or `Port x`.
[[nodiscard]] constexpr bool isCallable(TypeForm form) noexcept
{
    return form == TypeForm::Number || form == TypeForm::Named;
}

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
    std::string home; ///< The origin() of the module that defines it.
    TypeForm form {}; ///< Of a type: what it is.
    /// The declaration of a type; null if it is not known, as for an imported one.
    syntax::TypeDecl const* declaration = nullptr;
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

    /// Finds the module `name` in this one, and adds it if it is not there.
    [[nodiscard]] NameTable& module(std::string_view name, ModuleReason reason = ModuleReason::Definition);

    /// Adds a module, or the names in it if this one has a module of that name.
    void addModule(std::string_view name, std::shared_ptr<NameTable> const& table);

    /// Adds a type and its cases, also as names of their own.
    void addType(std::string_view name,
                 TypeRef const& type,
                 std::span<std::string const> cases,
                 TypeForm form,
                 syntax::TypeDecl const* declaration = nullptr);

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

    std::string _path;
    std::string _origin;
    std::map<std::string, std::vector<NameEntry>, std::less<>> _entries;
    /// The modules and types in `_entries`, by name and definitionKey(), since one name can have many.
    std::set<std::pair<std::string, std::string>> _containers;
    NameCounts _later;
    bool _isUnknown = false;
    bool _isOnlyPath = false;
};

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

/// @param declaration A type; may be null.
/// @return Its cases; none if it is no union.
[[nodiscard]] std::vector<std::string> casesOf(syntax::TypeDecl const* declaration);

/// @param declaration A type; may be null.
/// @return What it is.
[[nodiscard]] TypeForm formOf(syntax::TypeDecl const* declaration);

/// @param catalogue The built-in functions and types.
/// @return Their names, and those that are part of the language.
[[nodiscard]] NameTable namesOf(Catalogue const& catalogue);

/// @param interface A module.
/// @param path How the importing file calls it.
/// @return Its names.
[[nodiscard]] std::shared_ptr<NameTable> namesOf(ModuleInterface const& interface, std::string path);

} // namespace endo::frontend
