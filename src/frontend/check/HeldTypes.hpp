// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <vector>

#include <frontend/check/Inference.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Target.hpp>
#include <typedtree/Types.hpp>

namespace endo::frontend
{

/// @param imported The modules that a file imports.
/// @return These and all that they import themselves, each once. Types can mention the types of any of them.
[[nodiscard]] std::vector<ModuleInterface const*> reachableModules(ModuleExports const& imported);

/// Finds out whether a value of a type holds a value of a certain kind: as an element of a tuple or list, in
/// an option or result, or in a record or union. What a function can give counts only on request.
class HeldTypes
{
  public:
    /// Tells whether a type itself is of the kind.
    using Wanted = std::function<bool(typedtree::Type const&)>;

    /// What a value holds, besides what is a part of it.
    enum class Content : uint8_t
    {
        Now,       ///< Nothing else.
        AlsoLater, ///< Also what a `lazy`, `seq` or `ref` can give.
        AlsoCalls, ///< Also what a function gives: as its result, or to a function that it takes.
    };

    /// @param file The file; must outlive this object, like the modules.
    /// @param imported The modules that it imports.
    /// @param content What counts.
    HeldTypes(TypedFile const& file,
              ModuleExports const& imported,
              Wanted wanted,
              Content content = Content::Now);

    /// @param type A type of the file, see TypedFile::types.
    /// @return Whether a value of it is of the kind or holds one.
    [[nodiscard]] bool holds(typedtree::TypeId type) { return find(type) != nullptr; }

    /// @param type A type of the file.
    /// @return The first type of the kind that a value of it is or holds, or null. It is there until the next
    ///         call.
    [[nodiscard]] typedtree::Type const* find(typedtree::TypeId type);

    /// @param types The types of something else, such as an imported function.
    /// @param type One of them.
    /// @return Whether a value of it is of the kind or holds one.
    [[nodiscard]] bool holdsIn(typedtree::TypeTable const& types, typedtree::TypeId type);

    /// @param type A type of the file.
    /// @param named The names of some fields.
    /// @return The fields that are not among them and hold a value of the kind; none if the type is no
    /// record.
    [[nodiscard]] std::vector<std::string_view> otherFieldsHolding(typedtree::TypeId type,
                                                                   std::set<std::string_view> const& named);

  private:
    /// Looks for the kind in a type of the own table.
    /// @return The first one; nothing if there is none.
    [[nodiscard]] std::optional<typedtree::TypeId> search(typedtree::TypeId type);

    /// @param scheme The type of a part, as that of a function that takes the whole and returns the part.
    /// @param type The type of the whole.
    /// @return The type of the part in it; none after an error.
    [[nodiscard]] std::optional<typedtree::TypeId> partOf(Scheme const& scheme,
                                                          typedtree::NamedType const& type);

    /// What the variables of a type stand for.
    using Arguments = std::map<uint32_t, typedtree::TypeId>;

    /// Copies a type into the own table.
    [[nodiscard]] typedtree::TypeId copy(typedtree::TypeTable const& types,
                                         typedtree::TypeId id,
                                         Arguments const& arguments);

    /// @return The types of what can come out of a function: its result, and what it gives a function that it
    ///         takes.
    [[nodiscard]] std::vector<typedtree::TypeId> givenBy(typedtree::FunctionType const& type) const;

    /// @return The types of what a value of a type is made of.
    [[nodiscard]] std::vector<typedtree::TypeId> contentOf(typedtree::Type const& type);

    /// @return The types of what a value of a record, union or named type is made of.
    [[nodiscard]] std::vector<typedtree::TypeId> contentOfNamed(typedtree::NamedType const& type);

    TypedFile const& _file;
    Wanted _wanted;
    Content _content;
    std::map<TypeRef, TypeParts const*> _parts; ///< What the types with a name are made of.
    typedtree::TypeTable _types;                ///< The types that were looked at.
    /// The answers for types of the file, as types in `_types`.
    std::map<typedtree::TypeId, std::optional<typedtree::TypeId>> _known;
    std::set<typedtree::TypeId> _without; ///< Types in `_types` that hold nothing of the kind.
};

} // namespace endo::frontend
