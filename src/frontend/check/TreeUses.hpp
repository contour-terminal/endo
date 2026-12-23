// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// @param type A type.
/// @param parts Its new parts, as many as typedtree::partsOf() gives for it.
/// @return The same kind of type made of these parts.
[[nodiscard]] typedtree::Type withParts(typedtree::Type type, std::span<typedtree::TypeId const> parts);

/// @param limits The limits of a type variable.
/// @return Its restrictions in the tree, which has none for number types.
[[nodiscard]] typedtree::Generic genericFrom(std::span<TypeLimit const> limits);

/// Lists the built-in functions and types that a tree uses. Each one is added when it is first needed.
class TreeUses
{
  public:
    /// @param catalogue The built-in functions and types; must outlive this object.
    /// @param tree Receives them; must outlive this object.
    TreeUses(Catalogue const& catalogue, typedtree::Tree& tree): _catalogue { catalogue }, _tree { tree } {}

    /// Lists a built-in function or value.
    /// @param name Its name in the catalogue, or `force` or `args`.
    /// @return Its entry.
    typedtree::UsedFunction const& function(std::string_view name);

    /// Lists the built-in types that a type is made of, also those in their fields.
    /// @param type A type of the tree.
    /// @return Whether all of them have a form in the tree.
    [[nodiscard]] bool type(typedtree::TypeId type);

  private:
    [[nodiscard]] typedtree::UsedFunction describe(std::string_view name);
    [[nodiscard]] bool declare(std::string const& name);
    [[nodiscard]] std::optional<typedtree::TypeId> typeFrom(syntax::TypeExpr const& type);

    Catalogue const& _catalogue;
    typedtree::Tree& _tree;
    std::set<std::string, std::less<>> _functions;
    std::vector<bool> _isSeen; ///< Which types were looked at, by their ids.
};

} // namespace endo::frontend
