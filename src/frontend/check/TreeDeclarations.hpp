// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Scheme.hpp>
#include <frontend/check/Target.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

/// Knows what the types of a program are made of, and writes their declarations for a tree.
///
/// A type with a condition does not exist in a tree: its base type takes its place everywhere.
class TreeDeclarations
{
  public:
    /// @param file The file with the types that it declares itself; must outlive this object.
    /// @param imported The modules that it imports; must outlive this object.
    /// @param tree Receives the types that the declarations mention; must outlive this object.
    TreeDeclarations(TypedFile const& file, ModuleExports const& imported, typedtree::Tree& tree);

    /// @return The module of the types that the file itself declares: see Tree::moduleName().
    [[nodiscard]] std::string const& ownModule() const noexcept { return _ownModule; }

    /// @param type A type of the tree.
    /// @return Who finishes its values; null if nobody has to.
    [[nodiscard]] OwnedKind const* kindOf(typedtree::NamedType const& type) const;

    /// @param name A record or union, with the module that it has in the tree.
    /// @return Its declaration; nothing if it is too large.
    [[nodiscard]] std::optional<typedtree::TypeDecl> declarationOf(TypeName const& name);

    /// @param target A case of a union, `Some`, `None`, `Ok` or `Error`.
    /// @return How many values it holds.
    [[nodiscard]] std::size_t partCountOf(CaseRef const& target) const;

    /// @param scheme The type of something in an imported module.
    /// @return The type in the tree, with the same variables; nothing if it is too large.
    [[nodiscard]] std::optional<typedtree::TypeId> typeOf(Scheme const& scheme);

    /// @param module The name of an imported module, or of one that such a module imports.
    /// @return What is known about it, or null if there is no such module.
    [[nodiscard]] ModuleInterface const* findModule(std::string_view module) const;

  private:
    /// A type of another table that is copied into the tree.
    struct Copy
    {
        typedtree::TypeTable const& types;               ///< The table that has it.
        std::map<uint32_t, typedtree::TypeId> variables; ///< What each of its variables becomes.
        std::unordered_map<typedtree::TypeId, typedtree::TypeId> done; ///< The parts that are copied.
    };

    [[nodiscard]] TypeParts const* findParts(TypeName const& name) const;
    [[nodiscard]] std::optional<typedtree::TypeId> copied(Copy& copy, typedtree::TypeId type);
    [[nodiscard]] std::optional<typedtree::TypeId> copiedParts(Copy& copy, typedtree::TypeId type);
    /// @return The result of a function that takes a value of a declared type.
    /// @param arguments The type arguments of that type.
    [[nodiscard]] std::optional<typedtree::TypeId> resultFor(std::optional<Scheme> const& function,
                                                             std::span<typedtree::TypeId const> arguments);
    [[nodiscard]] std::optional<std::vector<typedtree::Field>> fieldsFrom(
        std::span<TypePart const> parts, std::span<typedtree::TypeId const> arguments);

    TypedFile const& _file;
    typedtree::Tree& _tree;
    std::string _ownModule;
    std::map<std::string, ModuleInterface const*, std::less<>> _modules;
    /// The types that stand for those with a condition, by these and their type arguments.
    std::map<std::pair<TypeName, std::vector<typedtree::TypeId>>, typedtree::TypeId> _bases;
    std::size_t _depth = 0; ///< How many types are around the one that is copied.
    std::size_t _steps = 0; ///< How many types were copied so far.
};

} // namespace endo::frontend
