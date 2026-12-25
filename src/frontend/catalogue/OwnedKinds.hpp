// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/Target.hpp>
#include <typedtree/Types.hpp>

namespace endo::frontend
{

/// Which rules say who finishes a value.
enum class FinishingRules : uint8_t
{
    Ownership, ///< Those of `own type`: always its owner.
    Resources, ///< Those of an open file, which others can keep: see findOwnership().
};

/// A kind of value that has an owner, who has to finish it.
struct OwnedKind
{
    std::string finishedBy;      ///< The function that finishes one, as in `closed by File.close`.
    Target function;             ///< The same function.
    std::string_view verb;       ///< For messages: "close".
    std::string_view participle; ///< "closed".
    FinishingRules rules {};     ///< Which rules it follows.
};

/// Knows the kinds: each type of the catalogue that is `closed by` a function, and in a file also those that
/// it and its modules declare in the same way.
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

    /// Adds the kind of a type of a program.
    void add(std::string const& module, std::string const& name, OwnedKind kind)
    {
        _kinds[module].insert_or_assign(name, std::move(kind));
    }

    /// @return All kinds. They stay where they are when this object is moved.
    [[nodiscard]] std::vector<std::reference_wrapper<OwnedKind const>> all() const
    {
        auto kinds = std::vector<std::reference_wrapper<OwnedKind const>> {};
        for (auto const& ofModule: _kinds | std::views::values)
            for (auto const& kind: ofModule | std::views::values)
                kinds.emplace_back(kind);
        return kinds;
    }

    /// @return Those that follow the rules for resources.
    [[nodiscard]] OwnedKinds resources() const
    {
        auto kinds = _kinds;
        for (auto& ofModule: kinds | std::views::values)
            std::erase_if(ofModule,
                          [](auto const& each) { return each.second.rules != FinishingRules::Resources; });
        return OwnedKinds { std::move(kinds) };
    }

    /// @return Whether a function finishes the values of a kind.
    [[nodiscard]] bool isFinishing(Target const& function) const
    {
        return std::ranges::any_of(_kinds | std::views::values, [&](auto const& kinds) {
            return std::ranges::contains(kinds | std::views::values, function, &OwnedKind::function);
        });
    }

  private:
    ByModule _kinds;
};

} // namespace endo::frontend
