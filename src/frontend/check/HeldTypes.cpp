// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <iterator>
#include <optional>
#include <ranges>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/check/HeldTypes.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::Type;
    using typedtree::TypeId;

    /// Changes the types that a type is made of.
    template <typename Change>
    struct PartsChanger
    {
        Change const& change;

        void operator()(typedtree::PrimitiveType& /*type*/) const {}

        void operator()(typedtree::TypeVariable& /*type*/) const {}

        void operator()(typedtree::FunctionType& type) const
        {
            type.parameter = change(type.parameter);
            type.result = change(type.result);
        }

        void operator()(typedtree::ListType& type) const { type.element = change(type.element); }

        void operator()(typedtree::OptionType& type) const { type.value = change(type.value); }

        void operator()(typedtree::ResultType& type) const
        {
            type.ok = change(type.ok);
            type.error = change(type.error);
        }

        void operator()(typedtree::TupleType& type) const { changeAll(type.elements); }

        void operator()(typedtree::RefType& type) const { type.value = change(type.value); }

        void operator()(typedtree::LazyType& type) const { type.value = change(type.value); }

        void operator()(typedtree::SeqType& type) const { type.element = change(type.element); }

        void operator()(typedtree::NamedType& type) const { changeAll(type.arguments); }

      private:
        void changeAll(std::vector<TypeId>& types) const
        {
            for (auto& type: types)
                type = change(type);
        }
    };

    /// @return The types of all parts, each as that of a function that takes the whole and returns the part.
    [[nodiscard]] std::vector<Scheme const*> schemesOf(TypeParts const& parts)
    {
        auto found = std::vector<Scheme const*> {};
        auto const add = [&](std::optional<Scheme> const& scheme) {
            if (scheme)
                found.push_back(&*scheme);
        };
        auto const& definition = parts.definition;
        if (auto const* const fields = std::get_if<std::vector<TypePart>>(&definition))
            for (auto const& field: *fields)
                add(field.type);
        else if (auto const* const cases = std::get_if<std::vector<CaseParts>>(&definition))
            for (auto const& each: *cases)
                for (auto const& part: each.parts)
                    add(part.type);
        else
            add(std::get<ConversionParts>(definition).base);
        return found;
    }
} // namespace

std::vector<ModuleInterface const*> reachableModules(ModuleExports const& imported)
{
    auto modules = std::vector<ModuleInterface const*> {};
    auto known = std::set<ModuleInterface const*> {};
    auto todo = std::vector<ModuleInterface const*> {};
    auto const add = [&](ModuleInterface const& module) {
        if (known.insert(&module).second)
            todo.push_back(&module);
    };
    for (auto const& module: imported | std::views::values)
        add(*module);
    while (!todo.empty())
    {
        auto const* const next = todo.back();
        todo.pop_back();
        modules.push_back(next);
        for (auto const& module: next->imports)
            add(*module);
    }
    return modules;
}

HeldTypes::HeldTypes(TypedFile const& file, ModuleExports const& imported, Wanted wanted):
    _file { file }, _wanted { std::move(wanted) }
{
    for (auto const& [name, parts]: file.declared)
        _parts.emplace(TypeRef { .module = {}, .name = name }, &parts);
    for (auto const* const module: reachableModules(imported))
        for (auto const& [name, type]: module->types)
            if (type.parts)
                _parts.emplace(TypeRef { .module = module->name, .name = name }, &*type.parts);
}

bool HeldTypes::holds(TypeId type)
{
    if (auto const known = _known.find(type); known != _known.end())
        return known->second;

    // A generic type can be made of ever larger types of its own kind; at some depth, the answer is no.
    constexpr auto MostTypes = std::size_t { 1000 };
    auto seen = std::set<TypeId> {};
    auto todo = std::vector { copy(_file.types, type, {}) };
    auto isFound = false;
    while (!todo.empty() && !isFound && seen.size() < MostTypes)
    {
        auto const next = todo.back();
        todo.pop_back();
        if (_without.contains(next) || !seen.insert(next).second)
            continue;
        auto const each = _types[next];
        isFound = _wanted(each);
        std::ranges::copy(contentOf(each), std::back_inserter(todo));
    }
    if (!isFound)
        _without.merge(seen);
    _known.emplace(type, isFound);
    return isFound;
}

TypeId HeldTypes::copy(typedtree::TypeTable const& types, TypeId id, Arguments const& arguments)
{
    auto type = types[id];
    if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&type))
        if (auto const argument = arguments.find(variable->index); argument != arguments.end())
            return argument->second;
    auto const change = [&](TypeId part) {
        return copy(types, part, arguments);
    };
    std::visit(PartsChanger<decltype(change)> { .change = change }, type);
    return _types.intern(std::move(type));
}

std::vector<TypeId> HeldTypes::contentOf(Type const& type)
{
    return std::visit(
        [&](auto const& node) -> std::vector<TypeId> {
            using Node = std::remove_cvref_t<decltype(node)>;
            if constexpr (std::is_same_v<Node, typedtree::NamedType>)
                return contentOfNamed(node);
            else if constexpr (std::is_same_v<Node, typedtree::ListType>
                               || std::is_same_v<Node, typedtree::OptionType>
                               || std::is_same_v<Node, typedtree::ResultType>
                               || std::is_same_v<Node, typedtree::TupleType>)
                return partsOf(type);
            else
                return {};
        },
        type);
}

std::vector<TypeId> HeldTypes::contentOfNamed(typedtree::NamedType const& type)
{
    auto const parts = _parts.find({ .module = type.module, .name = type.name });
    if (parts == _parts.end())
        return {};
    auto content = std::vector<TypeId> {};
    for (auto const* const scheme: schemesOf(*parts->second))
    {
        auto const* const function = std::get_if<typedtree::FunctionType>(&scheme->types[scheme->type]);
        auto const* const whole =
            function == nullptr ? nullptr
                                : std::get_if<typedtree::NamedType>(&scheme->types[function->parameter]);
        if (whole == nullptr)
            continue;
        auto arguments = Arguments {};
        for (auto const& [parameter, argument]: std::views::zip(whole->arguments, type.arguments))
            if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&scheme->types[parameter]))
                arguments.emplace(variable->index, argument);
        content.push_back(copy(scheme->types, function->result, arguments));
    }
    return content;
}

} // namespace endo::frontend
