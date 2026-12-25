// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/TreeDeclarations.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// @param type A type.
/// @param parts Its new parts, as many as typedtree::partsOf() gives for it.
/// @return The same kind of type made of these parts.
[[nodiscard]] typedtree::Type withParts(typedtree::Type type, std::span<typedtree::TypeId const> parts);
/// @param type A type of the checker.
/// @param types The types of a tree, which have its parts.
/// @return The same for the tree. A tree knows no lending: an argument with `mut` is a `ref` of its own
/// there, into which
///         the caller puts the value, and from which it takes the new one when the call has returned.
[[nodiscard]] typedtree::Type inTree(typedtree::Type type, typedtree::TypeTable& types);

/// @param limits The limits of a type variable.
/// @return Its restrictions in the tree, which has none for number types.
[[nodiscard]] typedtree::Generic genericFrom(std::span<TypeLimit const> limits);

/// @param property The name of a property.
/// @param half One of its functions.
/// @return The name of that function in the tree. No other function can have it.
[[nodiscard]] std::string accessorName(std::string_view property, syntax::AccessorKind half);

/// Lists the functions and types of the catalogue and of other modules that a tree uses. Each one is added
/// when it is first needed.
class TreeUses
{
  public:
    /// @param catalogue The built-in functions and types; must outlive this object.
    /// @param declarations Knows the types of other modules; must outlive this object.
    /// @param tree Receives them; must outlive this object.
    TreeUses(Catalogue const& catalogue, TreeDeclarations& declarations, typedtree::Tree& tree):
        _catalogue { catalogue }, _declarations { declarations }, _tree { tree }
    {
    }

    /// Lists a built-in function or value.
    /// @param name Its name in the catalogue, or `force` or `args`.
    /// @return Its entry.
    typedtree::UsedFunction const& function(std::string_view name);

    /// Lists a function or value of another module.
    /// @param target Its name.
    /// @return Its entry; null if its type is too large.
    typedtree::UsedFunction const* import(ImportRef const& target);

    /// Lists a half of a property of another module.
    /// @param property The property.
    /// @param half Which of its functions.
    /// @return Its entry; null if its type is too large.
    typedtree::UsedFunction const* accessor(ImportRef const& property, syntax::AccessorKind half);

    /// Lists the function that closes values of a type.
    /// @param type A type of the tree.
    /// @return The function; nothing if such a value need not be closed.
    [[nodiscard]] std::optional<typedtree::Target> closingFunctionOf(typedtree::TypeId type);

    /// Lists the types from elsewhere that a type is made of, also those in their fields.
    /// @param type A type of the tree.
    /// @return Whether all of them have a form in the tree.
    [[nodiscard]] bool type(typedtree::TypeId type);

  private:
    [[nodiscard]] typedtree::UsedFunction describe(std::string_view name);
    [[nodiscard]] bool declare(std::string const& name);
    [[nodiscard]] bool declareNew(CatalogueType const& known);
    [[nodiscard]] bool declareImported(TypeName const& name);
    [[nodiscard]] std::optional<typedtree::TypeId> typeFrom(syntax::TypeExpr const& type);

    Catalogue const& _catalogue;
    TreeDeclarations& _declarations;
    typedtree::Tree& _tree;
    std::set<std::string, std::less<>> _functions;
    /// The built-in types that are declared, and whether all of each has a form in the tree.
    std::map<std::string, bool, std::less<>> _builtinTypes;
    std::set<ImportRef> _imports;
    std::set<TypeName> _importedTypes; ///< Those that are declared, whatever their arguments are.
    std::vector<bool> _isSeen;         ///< Which types were looked at, by their ids.
};

} // namespace endo::frontend
