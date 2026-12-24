// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <deque>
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

HeldTypes::HeldTypes(TypedFile const& file, ModuleExports const& imported, Wanted wanted, Content content):
    _file { file }, _wanted { std::move(wanted) }, _content { content }
{
    for (auto const& [name, parts]: file.declared)
        _parts.emplace(TypeRef { .module = {}, .name = name }, &parts);
    for (auto const* const module: reachableModules(imported))
        for (auto const& [name, type]: module->types)
            if (type.parts)
                _parts.emplace(TypeRef { .module = module->name, .name = name }, &*type.parts);
}

HeldTypes::Answer const& HeldTypes::answerFor(TypeId type)
{
    auto known = _known.find(type);
    if (known == _known.end())
        known = _known.emplace(type, search(copy(_file.types, type, {}))).first;
    return known->second;
}

Type const* HeldTypes::find(TypeId type)
{
    auto const* const found = std::get_if<TypeId>(&answerFor(type));
    return found == nullptr ? nullptr : &_types[*found];
}

bool HeldTypes::holdsIn(typedtree::TypeTable const& types, TypeId type)
{
    return std::holds_alternative<TypeId>(search(copy(types, type, {})));
}

bool HeldTypes::canHoldIn(typedtree::TypeTable const& types, TypeId type)
{
    return search(copy(types, type, {})) != Answer { Unheld {} };
}

HeldTypes::Answer HeldTypes::search(TypeId type)
{
    // A generic type can be made of ever larger types of its own kind, so the search ends at some depth. The
    // types closest to the first one are looked at first, so that those larger ones do not hide them.
    constexpr auto MostTypes = std::size_t { 1000 };
    auto seen = std::set<TypeId> {};
    auto todo = std::deque { type };
    while (!todo.empty())
    {
        auto const next = todo.front();
        todo.pop_front();
        if (_without.contains(next) || seen.contains(next))
            continue;
        if (seen.size() == MostTypes)
            return TooLarge {}; // Nothing is known about the types that are left.
        seen.insert(next);
        auto const each = _types[next];
        if (_wanted(each))
            return next;
        std::ranges::copy(contentOf(each), std::back_inserter(todo));
    }
    _without.merge(seen);
    return Unheld {};
}

std::vector<std::pair<std::string_view, HeldTypes::Answer>> HeldTypes::otherFields(
    TypeId type, std::set<std::string_view> const& named)
{
    auto const own = _types[copy(_file.types, type, {})];
    auto const* const record = std::get_if<typedtree::NamedType>(&own);
    auto const parts =
        record == nullptr ? _parts.end() : _parts.find({ .module = record->module, .name = record->name });
    auto const* const fields =
        parts == _parts.end() ? nullptr : std::get_if<std::vector<TypePart>>(&parts->second->definition);
    if (fields == nullptr)
        return {};
    auto found = std::vector<std::pair<std::string_view, Answer>> {};
    for (auto const& field: *fields)
    {
        if (named.contains(field.name) || !field.type)
            continue;
        if (auto const part = partOf(*field.type, *record))
            found.emplace_back(field.name, search(*part));
    }
    return found;
}

std::vector<std::string_view> HeldTypes::otherFieldsHolding(TypeId type,
                                                            std::set<std::string_view> const& named)
{
    return otherFields(type, named) | std::views::filter([](auto const& field) {
               return std::holds_alternative<TypeId>(field.second);
           })
           | std::views::keys | std::ranges::to<std::vector<std::string_view>>();
}

bool HeldTypes::canOtherFieldsHold(TypeId type, std::set<std::string_view> const& named)
{
    return std::ranges::any_of(otherFields(type, named) | std::views::values,
                               [](Answer const& answer) { return answer != Answer { Unheld {} }; });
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
            else if constexpr (std::is_same_v<Node, typedtree::LazyType>
                               || std::is_same_v<Node, typedtree::SeqType>
                               || std::is_same_v<Node, typedtree::RefType>)
                return _content == Content::Now ? std::vector<TypeId> {} : partsOf(type);
            else if constexpr (std::is_same_v<Node, typedtree::FunctionType>)
                return _content == Content::AlsoCalls ? givenBy(node) : std::vector<TypeId> {};
            else
                return {};
        },
        type);
}

std::vector<TypeId> HeldTypes::givenBy(typedtree::FunctionType const& type) const
{
    auto given = std::vector { type.result };
    if (auto const* const taken = std::get_if<typedtree::FunctionType>(&_types[type.parameter]))
        given.push_back(taken->parameter);
    return given;
}

std::vector<TypeId> HeldTypes::contentOfNamed(typedtree::NamedType const& type)
{
    auto const parts = _parts.find({ .module = type.module, .name = type.name });
    if (parts == _parts.end())
        return {};
    auto content = std::vector<TypeId> {};
    for (auto const* const scheme: schemesOf(*parts->second))
        if (auto const part = partOf(*scheme, type))
            content.push_back(*part);
    return content;
}

std::optional<TypeId> HeldTypes::partOf(Scheme const& scheme, typedtree::NamedType const& type)
{
    auto const* const function = std::get_if<typedtree::FunctionType>(&scheme.types[scheme.type]);
    auto const* const whole =
        function == nullptr ? nullptr : std::get_if<typedtree::NamedType>(&scheme.types[function->parameter]);
    if (whole == nullptr)
        return std::nullopt;
    auto arguments = Arguments {};
    for (auto const& [parameter, argument]: std::views::zip(whole->arguments, type.arguments))
        if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&scheme.types[parameter]))
            arguments.emplace(variable->index, argument);
    return copy(scheme.types, function->result, arguments);
}

} // namespace endo::frontend
