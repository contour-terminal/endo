// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <ranges>
#include <utility>
#include <variant>

#include <frontend/check/TreeDeclarations.hpp>
#include <frontend/check/TreeUses.hpp>

namespace endo::frontend
{

using typedtree::TypeId;

namespace
{
    /// How deep types can be made of others, and how many types can be copied for one tree. With type
    /// parameters, a few declarations can stand for a type of any size.
    constexpr auto MaxDepth = std::size_t { 500 };
    constexpr auto MaxSteps = std::size_t { 1'000'000 };

    template <typename... Visitors>
    struct Overloaded: Visitors...
    {
        using Visitors::operator()...;
    };
} // namespace

TreeDeclarations::TreeDeclarations(TypedFile const& file,
                                   ModuleExports const& imported,
                                   typedtree::Tree& tree):
    _file { file }, _tree { tree }, _ownModule { tree.moduleName() }
{
    auto left = std::vector<ModuleInterface const*> {};
    for (auto const& module: imported | std::views::values)
        left.push_back(module.get());
    while (!left.empty())
    {
        auto const* const module = left.back();
        left.pop_back();
        if (!_modules.emplace(module->name, module).second)
            continue;
        for (auto const& inner: module->imports)
            left.push_back(inner.get());
    }
}

ModuleInterface const* TreeDeclarations::findModule(std::string_view module) const
{
    auto const known = _modules.find(module);
    return known == _modules.end() ? nullptr : known->second;
}

TypeParts const* TreeDeclarations::findParts(TypeName const& name) const
{
    if (name.module.empty() || name.module == _ownModule)
    {
        auto const own = _file.declared.find(name.name);
        return own == _file.declared.end() ? nullptr : &own->second;
    }
    auto const* const module = findModule(name.module);
    if (module == nullptr)
        return nullptr;
    auto const type = module->types.find(name.name);
    return type == module->types.end() || !type->second.parts ? nullptr : &*type->second.parts;
}

OwnedKind const* TreeDeclarations::kindOf(typedtree::NamedType const& type) const
{
    auto own = type;
    if (own.module == _ownModule)
        own.module.clear();
    return _file.ownedKinds.find(own);
}

std::optional<typedtree::TypeDecl> TreeDeclarations::declarationOf(TypeName const& name)
{
    auto const* const parts = findParts(name);
    if (parts == nullptr)
        return std::nullopt;

    // A parameter that stands for a value does not exist in the tree.
    auto parameters = std::vector<TypeId> {};
    for ([[maybe_unused]] auto const& type:
         parts->valueTypes | std::views::filter([](auto const& value) { return !value; }))
        parameters.push_back(
            _tree.types().intern(typedtree::TypeVariable { static_cast<uint32_t>(parameters.size()) }));
    auto result = typedtree::TypeDecl { .module = name.module,
                                        .name = name.name,
                                        .parameters = static_cast<uint32_t>(parameters.size()) };
    auto const isComplete =
        std::visit(Overloaded {
                       [&](std::vector<TypePart> const& fields) {
                           auto types = fieldsFrom(fields, parameters);
                           if (!types)
                               return false;
                           result.definition = typedtree::RecordDecl { *std::move(types) };
                           return true;
                       },
                       [&](std::vector<CaseParts> const& cases) {
                           auto declared = typedtree::UnionDecl {};
                           for (auto const& each: cases)
                           {
                               auto types = fieldsFrom(each.parts, parameters);
                               if (!types)
                                   return false;
                               declared.cases.push_back({ .name = each.name, .fields = *std::move(types) });
                           }
                           result.definition = std::move(declared);
                           return true;
                       },
                       [](ConversionParts const& /*conversions*/) { return false; },
                   },
                   parts->definition);
    if (auto const* const kind = kindOf({ .module = name.module, .name = name.name, .arguments = {} }))
        std::visit(
            [&]<typename Function>(Function const& function) {
                if constexpr (std::is_same_v<Function, TopLevelRef> || std::is_same_v<Function, ImportRef>)
                    result.closedBy = function;
            },
            kind->function);
    return isComplete ? std::optional { std::move(result) } : std::nullopt;
}

std::size_t TreeDeclarations::partCountOf(CaseRef const& target) const
{
    if (target.type.module == BuiltinModule)
        return isLanguageType(target.type.name) && target.name != "None" ? 1 : 0;
    auto const* const parts = findParts({ .module = target.type.module, .name = target.type.name });
    auto const* const cases =
        parts == nullptr ? nullptr : std::get_if<std::vector<CaseParts>>(&parts->definition);
    if (cases == nullptr)
        return 0;
    auto const known = std::ranges::find(*cases, target.name, &CaseParts::name);
    return known == cases->end() ? 0 : known->parts.size();
}

std::optional<TypeId> TreeDeclarations::typeOf(Scheme const& scheme)
{
    auto copy = Copy { .types = scheme.types, .variables = {}, .done = {} };
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(scheme.variables.size())))
        copy.variables.emplace(index, _tree.types().intern(typedtree::TypeVariable { index }));
    return copied(copy, scheme.type);
}

std::optional<std::vector<typedtree::Field>> TreeDeclarations::fieldsFrom(std::span<TypePart const> parts,
                                                                          std::span<TypeId const> arguments)
{
    auto fields = std::vector<typedtree::Field> {};
    for (auto const& part: parts)
    {
        auto const type = resultFor(part.type, arguments);
        if (!type)
            return std::nullopt;
        fields.push_back({ .name = part.name, .type = *type });
    }
    return fields;
}

std::optional<TypeId> TreeDeclarations::resultFor(std::optional<Scheme> const& function,
                                                  std::span<TypeId const> arguments)
{
    if (!function)
        return std::nullopt;
    auto const* const type = std::get_if<typedtree::FunctionType>(&function->types[function->type]);
    auto const* const whole =
        type == nullptr ? nullptr : std::get_if<typedtree::NamedType>(&function->types[type->parameter]);
    if (whole == nullptr)
        return std::nullopt;
    auto copy = Copy { .types = function->types, .variables = {}, .done = {} };
    for (auto const& [parameter, argument]: std::views::zip(whole->arguments, arguments))
        if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&function->types[parameter]))
            copy.variables.emplace(variable->index, argument);
    return copied(copy, type->result);
}

std::optional<TypeId> TreeDeclarations::copied(Copy& copy, TypeId type)
{
    if (auto const known = copy.done.find(type); known != copy.done.end())
        return known->second;
    if (_depth == MaxDepth || _steps == MaxSteps)
        return std::nullopt;
    ++_steps;
    ++_depth;
    auto const result = copiedParts(copy, type);
    --_depth;
    if (result)
        copy.done.emplace(type, *result);
    return result;
}

std::optional<TypeId> TreeDeclarations::copiedParts(Copy& copy, TypeId type)
{
    auto const& source = copy.types[type];
    if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&source))
    {
        auto const known = copy.variables.find(variable->index);
        return known == copy.variables.end() ? std::nullopt : std::optional { known->second };
    }
    auto parts = typedtree::partsOf(source);
    for (auto& part: parts)
    {
        auto const known = copied(copy, part);
        if (!known)
            return std::nullopt;
        part = *known;
    }
    auto result = inTree(withParts(source, parts), _tree.types());
    auto* const named = std::get_if<typedtree::NamedType>(&result);
    if (named == nullptr || named->module == BuiltinModule)
        return _tree.types().intern(std::move(result));

    if (named->module.empty())
        named->module = _ownModule;
    auto const* const declared = findParts({ .module = named->module, .name = named->name });
    auto const* const conversions =
        declared == nullptr ? nullptr : std::get_if<ConversionParts>(&declared->definition);
    if (conversions == nullptr)
        return _tree.types().intern(std::move(result));
    auto key = std::pair { TypeName { .module = named->module, .name = named->name }, std::move(parts) };
    if (auto const known = _bases.find(key); known != _bases.end())
        return known->second;
    auto const base = resultFor(conversions->base, key.second);
    if (base)
        _bases.emplace(std::move(key), *base);
    return base;
}

} // namespace endo::frontend
