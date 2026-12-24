// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <set>
#include <utility>
#include <variant>

#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/OwnedValues.hpp>
#include <frontend/check/OwnershipRemarks.hpp>

namespace endo::frontend
{

namespace
{
    /// @return How a parameter is called in the lines: by its name, or by its number if it has none.
    [[nodiscard]] std::string textOf(std::span<std::string const> parameters, std::size_t number)
    {
        return number < parameters.size() && !parameters[number].empty()
                   ? std::format("'{}'", parameters[number])
                   : std::format("argument {}", number + 1);
    }

    /// @return The other parameters that get one, as `'f', 'g' and 'k'`; empty if there are none. A function
    /// that
    ///         gets its own result, as in `f (f x)`, cannot keep more of itself than it has.
    [[nodiscard]] std::string borrowersOf(OwnedName const& name, std::size_t number)
    {
        auto const lentTo = name.sources.stored[number].lentTo;
        auto names = std::vector<std::string> {};
        for (auto const other: std::views::iota(std::size_t { 0 }, StoredArgument::MaxParameters))
            if (other != number && ((lentTo >> other) & 0b1) != 0)
                names.push_back(textOf(name.parameters, other));
        auto text = std::string {};
        for (auto const& [index, each]: std::views::enumerate(names))
        {
            auto const isLast = static_cast<std::size_t>(index) + 1 == names.size();
            if (index != 0)
                text += isLast ? " and " : ", ";
            text += each;
        }
        return text;
    }

    /// @return What may still have an argument when the function has returned; empty if nothing has.
    [[nodiscard]] std::string keepsRemark(OwnedName const& name, std::size_t number)
    {
        auto const& stored = name.sources.stored;
        auto const text = textOf(name.parameters, number);
        if (number >= stored.size() || stored[number].canBeStored)
            return std::format("may keep {}", text);
        auto const borrowers = borrowersOf(name, number);
        return borrowers.empty() ? borrowers
                                 : std::format("gives {} to {}, which may keep it", text, borrowers);
    }

    /// Notes the variables in a type, also in those of the functions in it.
    void addVariables(typedtree::TypeTable const& types, typedtree::TypeId type, std::set<uint32_t>& found)
    {
        if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&types[type]))
            found.insert(variable->index);
        for (auto const part: typedtree::partsOf(types[type]))
            addVariables(types, part, found);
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
    // The type tells itself that such a value comes from an argument, also from a function that is one.
    auto ofArguments = std::set<uint32_t> {};
    auto given = HeldTypes {
        file,
        imported,
        [&](typedtree::Type const& type) {
            auto const* const variable = std::get_if<typedtree::TypeVariable>(&type);
            return isOwned(type) && (variable == nullptr || !ofArguments.contains(variable->index));
        },
        HeldTypes::Content::AlsoCalls,
    };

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
            if (auto remark = keepsRemark(name, number);
                !remark.empty() && taken.canHoldIn(types, function->parameter))
                remarks.push_back(std::move(remark));
            addVariables(types, function->parameter, ofArguments);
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
