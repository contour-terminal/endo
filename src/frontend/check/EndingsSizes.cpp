// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <ranges>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <variant>

#include <frontend/check/EndingsSizes.hpp>
#include <frontend/check/NumberText.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::TypeId;

    /// An operator that changes a number by a literal.
    struct StepRow
    {
        syntax::BinaryOp op {};
        SizeRelation relation {};
        bool isOneAllowed {}; ///< Whether the literal can be 1.
    };

    constexpr auto StepRows = std::to_array<StepRow>({
        { .op = syntax::BinaryOp::Subtract, .relation = SizeRelation::Less, .isOneAllowed = true },
        { .op = syntax::BinaryOp::Add, .relation = SizeRelation::More, .isOneAllowed = true },
        { .op = syntax::BinaryOp::Divide, .relation = SizeRelation::Divided, .isOneAllowed = false },
    });

    /// How one gets from a value to one of a type variable in its type.
    enum class Way : uint8_t
    {
        Inside, ///< It is the value, or in its lists, options and tuples.
        Gives,  ///< The value can give it in any other way, as the result of a function.
        Takes,  ///< The value is a function that takes it, or has one.
    };

    /// @return The ways from a value of a type to those of a variable.
    [[nodiscard]] std::set<Way> waysTo(uint32_t variable, typedtree::TypeTable const& types, TypeId type)
    {
        auto ways = std::set<Way> {};
        // A type can have thousands of arrows, so nothing here calls itself.
        auto seen = std::set<std::pair<TypeId, Way>> { { type, Way::Inside } };
        auto open = std::vector<std::pair<TypeId, Way>> { { type, Way::Inside } };
        auto const add = [&](TypeId part, Way way) {
            if (seen.emplace(part, way).second)
                open.emplace_back(part, way);
        };
        while (!open.empty())
        {
            auto const [id, way] = open.back();
            open.pop_back();
            auto const& node = types[id];
            auto const outside = way == Way::Inside ? Way::Gives : way;
            if (auto const* const found = std::get_if<typedtree::TypeVariable>(&node))
            {
                if (found->index == variable)
                    ways.insert(way);
            }
            else if (auto const* const function = std::get_if<typedtree::FunctionType>(&node))
            {
                add(function->parameter, way == Way::Takes ? Way::Gives : Way::Takes);
                add(function->result, outside);
            }
            else if (std::holds_alternative<typedtree::RefType>(node)
                     || std::holds_alternative<typedtree::NamedType>(node))
            {
                // One can write into a ref, and nobody looks into a named type here.
                for (auto const part: typedtree::partsOf(node))
                {
                    add(part, Way::Gives);
                    add(part, Way::Takes);
                }
            }
            else
            {
                auto const isPlain = std::holds_alternative<typedtree::ListType>(node)
                                     || std::holds_alternative<typedtree::OptionType>(node)
                                     || std::holds_alternative<typedtree::TupleType>(node);
                for (auto const part: typedtree::partsOf(node))
                    add(part, isPlain ? way : outside);
            }
        }
        return ways;
    }

    /// Takes a function type apart.
    /// @return The types of all its parameters, and that behind the last arrow.
    [[nodiscard]] std::pair<std::vector<TypeId>, TypeId> arrowsOf(typedtree::TypeTable const& types,
                                                                  TypeId type)
    {
        auto parameters = std::vector<TypeId> {};
        while (auto const* const function = std::get_if<typedtree::FunctionType>(&types[type]))
        {
            parameters.push_back(function->parameter);
            type = function->result;
        }
        return { std::move(parameters), type };
    }

    [[nodiscard]] constexpr bool isWholeOrPart(Size size) noexcept
    {
        return size.relation == SizeRelation::Same || size.relation == SizeRelation::Part;
    }
} // namespace

Size sizeOfPart(Size whole) noexcept
{
    return isWholeOrPart(whole) ? Size { .relation = SizeRelation::Part, .parameter = whole.parameter }
                                : Size {};
}

Size sizeOfElement(Size list) noexcept
{
    return list.relation == SizeRelation::PartElements
               ? Size { .relation = SizeRelation::Part, .parameter = list.parameter }
               : sizeOfPart(list);
}

Size sizeOfRest(Size list) noexcept
{
    return list.relation == SizeRelation::PartElements ? list : sizeOfPart(list);
}

SizeRelation stepOf(syntax::BinaryOp op, syntax::Expr const& right)
{
    auto const* const row = syntax::findRow(StepRows, op, &StepRow::op);
    auto const* const number = std::get_if<syntax::NumberLit>(&right.node);
    if (row == nullptr || number == nullptr || number->unit || number->text.starts_with('-')
        || formOf(number->text) != NumberForm::Whole)
        return SizeRelation::Unknown;
    auto const digits = decimalOf(number->text);
    return digits == "0" || (digits == "1" && !row->isOneAllowed) ? SizeRelation::Unknown : row->relation;
}

CallSizes::CallSizes(CalleeType callee): _callee { std::move(callee) }
{
    std::tie(_parameters, _result) = arrowsOf(*_callee.types, _callee.type);
}

bool CallSizes::takesFunction(std::size_t index) const
{
    return index < _parameters.size()
           && std::holds_alternative<typedtree::FunctionType>((*_callee.types)[_parameters[index]]);
}

std::vector<Size> CallSizes::givenTo(std::size_t index, std::span<Size const> arguments)
{
    auto given = std::vector<Size> {};
    for (auto const type: arrowsOf(*_callee.types, _parameters.at(index)).first)
        given.push_back(sizeOf(type, arguments));
    return given;
}

Size CallSizes::ofResult(std::span<Size const> arguments)
{
    // Only a list: any other value that comes out of a call is unknown.
    return arguments.size() == _parameters.size() && !variableIn(_result) ? sizeOf(_result, arguments)
                                                                          : Size {};
}

std::optional<uint32_t> CallSizes::variableIn(TypeId type) const
{
    auto const* const variable = std::get_if<typedtree::TypeVariable>(&(*_callee.types)[type]);
    return variable != nullptr && std::ranges::contains(_callee.variables, variable->index)
               ? std::optional { variable->index }
               : std::nullopt;
}

Size CallSizes::sizeOf(TypeId type, std::span<Size const> arguments)
{
    if (auto const variable = variableIn(type))
        return sizeOfVariable(*variable, arguments);
    auto const* const list = std::get_if<typedtree::ListType>(&(*_callee.types)[type]);
    auto const element = list == nullptr ? std::nullopt : variableIn(list->element);
    if (!element)
        return {};
    auto const size = sizeOfVariable(*element, arguments);
    return size.relation == SizeRelation::Part
               ? Size { .relation = SizeRelation::PartElements, .parameter = size.parameter }
               : Size {};
}

Size CallSizes::sizeOfVariable(uint32_t variable, std::span<Size const> arguments)
{
    auto const known = _known.find(variable);
    return known != _known.end()
               ? known->second
               : _known.emplace(variable, computeVariable(variable, arguments)).first->second;
}

Size CallSizes::computeVariable(uint32_t variable, std::span<Size const> arguments) const
{
    auto const& types = *_callee.types;
    // Who gets a function that takes such values can call it with any.
    if (waysTo(variable, types, _result).contains(Way::Takes))
        return {};
    auto all = std::optional<Size> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, _parameters.size()))
    {
        auto const type = _parameters[index];
        auto const ways = waysTo(variable, types, type);
        if (ways.contains(Way::Gives))
            return {};
        if (!ways.contains(Way::Inside))
            continue;
        auto const argument = index < arguments.size() ? arguments[index] : Size {};
        auto const isList = std::holds_alternative<typedtree::ListType>(types[type]);
        auto const size = variableIn(type) ? argument
                          : isList         ? sizeOfElement(argument)
                                           : sizeOfPart(argument);
        if (size.relation != SizeRelation::Part || (all && *all != size))
            return {};
        all = size;
    }
    return all.value_or(Size {});
}

} // namespace endo::frontend
