// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <functional>
#include <map>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>

#include <typedtree/Types.hpp>

namespace endo::frontend
{

/// A kind of value that has an owner, who has to finish it.
struct OwnedKind
{
    std::string finishedBy;      ///< The function that finishes one, as in `closed by File.close`.
    std::string_view verb;       ///< For messages: "close".
    std::string_view participle; ///< "closed".
};

/// Knows the kinds. Today: each type of the catalogue that is `closed by` a function. A later kind is another
/// entry.
class OwnedKinds
{
  public:
    /// The kinds by the names of their types, each name by that of its module.
    using ByModule = std::map<std::string, std::map<std::string, OwnedKind, std::less<>>, std::less<>>;

    OwnedKinds() = default; ///< No kinds at all.

    explicit OwnedKinds(ByModule kinds): _kinds { std::move(kinds) } {}

    /// @return The kind of the values of a type; null if nobody has to finish them. It stays where it is when
    ///         this object is moved.
    [[nodiscard]] OwnedKind const* find(typedtree::Type const& type) const
    {
        auto const* const named = std::get_if<typedtree::NamedType>(&type);
        if (named == nullptr)
            return nullptr;
        auto const module = _kinds.find(named->module);
        if (module == _kinds.end())
            return nullptr;
        auto const known = module->second.find(named->name);
        return known == module->second.end() ? nullptr : &known->second;
    }

    /// @param function The name of a function in the catalogue.
    /// @return Whether it finishes the values of a kind.
    [[nodiscard]] bool isFinishing(std::string_view function) const
    {
        return std::ranges::any_of(_kinds | std::views::values, [&](auto const& kinds) {
            return std::ranges::contains(kinds | std::views::values, function, &OwnedKind::finishedBy);
        });
    }

  private:
    ByModule _kinds;
};

} // namespace endo::frontend
