// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <variant>

#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/OwnedValues.hpp>
#include <frontend/check/OwnershipRemarks.hpp>

namespace endo::frontend
{

namespace
{
    /// @return Whether a function may keep an argument; also if nobody knows.
    [[nodiscard]] bool mayKeep(ResultSources const& sources, std::size_t number)
    {
        if (number >= sources.stored.size())
            return true;
        auto const& stored = sources.stored[number];
        return stored.canBeStored || stored.lentTo != 0;
    }

    /// @param name That of the parameter; empty if it has none.
    [[nodiscard]] std::string keepsRemark(std::string_view name, std::size_t number)
    {
        return name.empty() ? std::format("may keep argument {}", number + 1)
                            : std::format("may keep '{}'", name);
    }

    /// Whose the result of a function is, by what is found out about one argument after the other.
    struct ResultOwner
    {
        bool isUnsure = false;
        bool belongs = false; ///< Whether it can be the value of a name.

        /// @param isFunction Whether the argument is a function. Nobody knows what that gives.
        void add(Kept kept, bool isFunction)
        {
            if (kept == Kept::Nothing || kept == Kept::Never)
                return;
            if (isFunction || kept == Kept::Unsure || kept == Kept::ByFunction)
                isUnsure = true;
            else
                belongs = true;
        }

        /// @return What is said about it; empty if it belongs to a name, or if there is none.
        [[nodiscard]] std::string_view remark(bool hasNew) const
        {
            if (isUnsure || (hasNew && belongs))
                return UnknownOwner;
            return hasNew ? GivesNewValue : std::string_view {};
        }
    };
} // namespace

std::vector<std::string> ownershipRemarks(OwnedName const& name,
                                          TypedFile const& file,
                                          ModuleExports const& imported,
                                          OwnedKinds const& kinds)
{
    // What can be compared or is a number is neither code nor has to be closed.
    auto const isOpen = [&](typedtree::Type const& type) {
        auto const* const variable = std::get_if<typedtree::TypeVariable>(&type);
        return variable != nullptr
               && (variable->index >= name.type.variables.size()
                   || std::ranges::all_of(name.type.variables[variable->index],
                                          [](TypeLimit limit) { return limit == TypeLimit::FunctionFree; }));
    };
    auto const isOwned = [&](typedtree::Type const& type) {
        return kinds.find(type) != nullptr || isOpen(type);
    };
    auto taken = HeldTypes {
        file,
        imported,
        [&](typedtree::Type const& type) { return isOwned(type) || isCode(type); },
        HeldTypes::Content::AlsoLater,
    };
    auto given = HeldTypes { file, imported, isOwned, HeldTypes::Content::AlsoCalls };

    auto const& types = name.type.types;
    auto const& sources = name.sources;
    auto remarks = std::vector<std::string> {};
    auto owner = ResultOwner { .isUnsure = sources.isUnsure, .belongs = !sources.owner.empty() };
    auto result = name.type.type;
    if (name.kind == ValueKind::Value)
    {
        auto number = std::size_t { 0 };
        while (auto const* const function = std::get_if<typedtree::FunctionType>(&types[result]))
        {
            if (mayKeep(sources, number) && taken.canHoldIn(types, function->parameter))
                remarks.push_back(keepsRemark(
                    number < name.parameters.size() ? name.parameters[number] : std::string {}, number));
            if (number < sources.parameters.size())
                owner.add(sources.parameters[number],
                          std::holds_alternative<typedtree::FunctionType>(types[function->parameter]));
            result = function->result;
            ++number;
        }
        if (number == 0)
            return remarks;
    }
    if (name.kind != ValueKind::WriteOnly && given.canHoldIn(types, result))
        if (auto const remark = owner.remark(sources.hasNew); !remark.empty())
            remarks.emplace_back(remark);
    // Whatever the code of the `set` does, an assignment counts as keeping, see StoredValues.cpp.
    if ((name.kind == ValueKind::WriteOnly || name.kind == ValueKind::ReadWrite)
        && taken.canHoldIn(types, name.type.type))
        remarks.emplace_back(KeepsAssigned);
    return remarks;
}

} // namespace endo::frontend
