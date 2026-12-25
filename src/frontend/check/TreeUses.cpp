// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <ranges>
#include <utility>

#include <frontend/check/Target.hpp>
#include <frontend/check/TreeUses.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::TypeId;

    /// The restriction in the tree for a limit.
    struct ConstraintRow
    {
        TypeLimit limit;
        typedtree::Constraint constraint;
    };

    constexpr auto Constraints = std::to_array<ConstraintRow>({
        { .limit = TypeLimit::Comparable, .constraint = typedtree::Constraint::Comparable },
        { .limit = TypeLimit::Ordered, .constraint = typedtree::Constraint::Ordered },
        { .limit = TypeLimit::FunctionFree, .constraint = typedtree::Constraint::FunctionFree },
    });

    /// A type of the language with one parameter, as the fields of built-in records have it.
    struct ConstructorRow
    {
        std::string_view name;
        typedtree::Type (*make)(TypeId part);
    };

    constexpr auto Constructors = std::to_array<ConstructorRow>({
        { .name = "list",
          .make = [](TypeId part) -> typedtree::Type { return typedtree::ListType { part }; } },
        { .name = "option",
          .make = [](TypeId part) -> typedtree::Type { return typedtree::OptionType { part }; } },
    });

    /// Puts new parts in the place of the old ones, in the order of typedtree::partsOf().
    struct PartWriter
    {
        std::span<TypeId const> parts;

        void operator()(typedtree::PrimitiveType& /*type*/) const {}

        void operator()(typedtree::TypeVariable& /*type*/) const {}

        void operator()(typedtree::FunctionType& type) const
        {
            // What it does with its parameter stays.
            type.parameter = parts[0];
            type.result = parts[1];
        }

        void operator()(typedtree::ListType& type) const { type.element = parts[0]; }

        void operator()(typedtree::OptionType& type) const { type.value = parts[0]; }

        void operator()(typedtree::ResultType& type) const { type = { .ok = parts[0], .error = parts[1] }; }

        void operator()(typedtree::TupleType& type) const
        {
            type.elements.assign(parts.begin(), parts.end());
        }

        void operator()(typedtree::RefType& type) const { type.value = parts[0]; }

        void operator()(typedtree::LazyType& type) const { type.value = parts[0]; }

        void operator()(typedtree::SeqType& type) const { type.element = parts[0]; }

        void operator()(typedtree::NamedType& type) const
        {
            type.arguments.assign(parts.begin(), parts.end());
        }
    };
} // namespace

typedtree::Type withParts(typedtree::Type type, std::span<TypeId const> parts)
{
    std::visit(PartWriter { parts }, type);
    return type;
}

typedtree::Type inTree(typedtree::Type type, typedtree::TypeTable& types)
{
    if (auto* const function = std::get_if<typedtree::FunctionType>(&type))
    {
        if (function->passing == typedtree::Passing::Change)
            function->parameter = types.intern(typedtree::RefType { function->parameter });
        function->passing = typedtree::Passing::Look;
    }
    return type;
}

typedtree::Generic genericFrom(std::span<TypeLimit const> limits)
{
    auto generic = typedtree::Generic {};
    for (auto const& row: Constraints)
        if (std::ranges::contains(limits, row.limit))
            generic.push_back(row.constraint);
    return generic;
}

std::string accessorName(std::string_view property, syntax::AccessorKind half)
{
    // The number of a second property of this name comes last, as in typedtree::exportNamesOf().
    auto const mark = std::min(property.find(SessionMark), property.size());
    return std::format("{}{}{}",
                       property.substr(0, mark),
                       half == syntax::AccessorKind::Set ? ".set" : "",
                       property.substr(mark));
}

typedtree::UsedFunction const& TreeUses::function(std::string_view name)
{
    auto const target = typedtree::Target { BuiltinRef { std::string { name } } };
    if (!_functions.contains(name))
    {
        _functions.emplace(name);
        auto described = describe(name);
        std::ignore = type(described.type);
        _tree.useFunction(std::move(described));
    }
    return *_tree.findUsedFunction(target);
}

typedtree::UsedFunction TreeUses::describe(std::string_view name)
{
    auto& types = _tree.types();
    auto result = typedtree::UsedFunction { .target = BuiltinRef { std::string { name } } };
    if (auto const* const known = _catalogue.findFunction(name))
    {
        // The parts of a type stand in front of it.
        auto ids = std::vector<TypeId> {};
        for (auto const index:
             std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(known->type.types.size())))
        {
            auto const& type = known->type.types[TypeId { index }];
            auto parts = typedtree::partsOf(type);
            for (auto& part: parts)
                part = ids[std::to_underlying(part)];
            ids.push_back(types.intern(inTree(withParts(type, parts), types)));
        }
        result.type = ids[std::to_underlying(known->type.type)];
        result.arity = known->arity;
        for (auto const& limits: known->type.variables)
            result.generics.push_back(genericFrom(limits));
        result.marks = known->marks;
        return result;
    }
    if (name == "force")
    {
        auto const value = types.intern(typedtree::TypeVariable { 0 });
        result.type = types.intern(typedtree::FunctionType {
            .parameter = types.intern(typedtree::LazyType { value }), .result = value });
        result.arity = 1;
        result.generics.emplace_back();
        return result;
    }
    // `args`
    result.type = types.intern(
        typedtree::ListType { types.intern(typedtree::PrimitiveType { typedtree::Primitive::Str }) });
    return result;
}

bool TreeUses::type(TypeId type)
{
    auto isComplete = true;
    auto left = std::vector { type };
    while (!left.empty())
    {
        auto const next = left.back();
        left.pop_back();
        auto const index = std::to_underlying(next);
        if (index >= _isSeen.size())
            _isSeen.resize(_tree.types().size());
        if (_isSeen[index])
            continue;
        _isSeen[index] = true;
        auto const& known = _tree.types()[next];
        std::ranges::copy(typedtree::partsOf(known), std::back_inserter(left));
        auto const* const named = std::get_if<typedtree::NamedType>(&known);
        if (named == nullptr || named->module == _declarations.ownModule())
            continue;
        // The list of types can grow while the name is in use.
        auto const name = TypeName { .module = named->module, .name = named->name };
        isComplete =
            (name.module == BuiltinModule ? declare(name.name) : declareImported(name)) && isComplete;
    }
    return isComplete;
}

typedtree::UsedFunction const* TreeUses::import(ImportRef const& target)
{
    if (!_imports.contains(target))
    {
        auto const* const module = _declarations.findModule(target.module);
        auto const& value = module->values.at(target.name);
        auto const known =
            value.type.and_then([&](Scheme const& scheme) { return _declarations.typeOf(scheme); });
        if (!known || !type(*known))
            return nullptr;
        auto generics = value.type->variables
                        | std::views::transform([](auto const& limits) { return genericFrom(limits); })
                        | std::ranges::to<std::vector>();
        _tree.useFunction({ .target = target,
                            .type = *known,
                            .arity = value.arity,
                            .generics = std::move(generics),
                            .marks = {},
                            .isMutable = value.isMutable });
        _imports.insert(target);
    }
    return _tree.findUsedFunction(target);
}

typedtree::UsedFunction const* TreeUses::accessor(ImportRef const& property, syntax::AccessorKind half)
{
    auto const target = ImportRef { .module = property.module, .name = accessorName(property.name, half) };
    if (!_imports.contains(target))
    {
        auto const& value = _declarations.findModule(property.module)->values.at(property.name);
        auto const known =
            value.type.and_then([&](Scheme const& scheme) { return _declarations.typeOf(scheme); });
        if (!known || !type(*known))
            return nullptr;
        auto& types = _tree.types();
        auto const unit = types.intern(typedtree::PrimitiveType { typedtree::Primitive::Unit });
        auto const isGetter = half == syntax::AccessorKind::Get;
        auto const function = types.intern(typedtree::FunctionType { .parameter = isGetter ? unit : *known,
                                                                     .result = isGetter ? *known : unit });
        _tree.useFunction(
            { .target = target, .type = function, .arity = value.arity, .generics = {}, .marks = {} });
        _imports.insert(target);
    }
    return _tree.findUsedFunction(target);
}

std::optional<typedtree::Target> TreeUses::closingFunctionOf(TypeId type)
{
    auto const* const named = std::get_if<typedtree::NamedType>(&_tree.types()[type]);
    auto const* const kind = named == nullptr ? nullptr : _declarations.kindOf(*named);
    if (kind == nullptr)
        return std::nullopt;
    if (auto const* const builtin = std::get_if<BuiltinRef>(&kind->function))
        return typedtree::toTarget(function(builtin->name).target);
    if (auto const* const other = std::get_if<ImportRef>(&kind->function))
    {
        if (import(*other) == nullptr)
            return std::nullopt;
        return typedtree::Target { *other };
    }
    return typedtree::Target { std::get<TopLevelRef>(kind->function) };
}

bool TreeUses::declareImported(TypeName const& name)
{
    if (!_importedTypes.insert(name).second)
        return true; // If something in it has no form in the tree, the first use has told so.
    auto declaration = _declarations.declarationOf(name);
    if (!declaration)
        return false;
    auto types = std::vector<TypeId> {};
    auto const add = [&](std::vector<typedtree::Field> const& fields) {
        std::ranges::copy(fields | std::views::transform(&typedtree::Field::type), std::back_inserter(types));
    };
    if (auto const* const record = std::get_if<typedtree::RecordDecl>(&declaration->definition))
        add(record->fields);
    if (auto const* const declared = std::get_if<typedtree::UnionDecl>(&declaration->definition))
        for (auto const& each: declared->cases)
            add(each.fields);
    _tree.useType(*std::move(declaration));
    auto isComplete = true;
    for (auto const each: types)
        isComplete = type(each) && isComplete;
    return isComplete;
}

bool TreeUses::declare(std::string const& name)
{
    auto const* const known = _catalogue.findType(name);
    if (known == nullptr)
        return false;
    // One with type arguments comes once for each kind of them.
    if (auto const done = _builtinTypes.find(name); done != _builtinTypes.end())
        return done->second;
    // It can stand in its own fields.
    _builtinTypes.emplace(name, true);
    auto const isComplete = declareNew(*known);
    _builtinTypes.insert_or_assign(name, isComplete);
    return isComplete;
}

bool TreeUses::declareNew(CatalogueType const& known)
{
    auto const& name = known.name;
    auto declaration = typedtree::UsedType { .module = std::string { BuiltinModule }, .name = name };
    if (!known.closedBy.empty())
        declaration.closedBy = BuiltinRef { known.closedBy };
    if (known.declaration == nullptr)
    {
        declaration.definition = typedtree::OpaqueDecl {};
        declaration.parameters = known.parameters;
        _tree.useType(std::move(declaration));
        return true;
    }
    if (auto const* const choice = std::get_if<syntax::UnionDecl>(&known.declaration->definition))
    {
        auto cases = typedtree::UnionDecl {};
        for (auto const& each: choice->cases)
            cases.cases.push_back({ .name = each.name.name, .fields = {} });
        declaration.definition = std::move(cases);
        _tree.useType(std::move(declaration));
        return true;
    }
    auto const* const record = std::get_if<syntax::RecordDecl>(&known.declaration->definition);
    if (record == nullptr || !known.declaration->parameters.empty())
        return false;
    auto fields = typedtree::RecordDecl {};
    for (auto const& field: record->fields)
    {
        auto const type = typeFrom(*field.type);
        if (!type)
            return false;
        fields.fields.push_back({ .name = field.name, .type = *type });
    }
    auto isComplete = true;
    for (auto const& field: fields.fields)
        isComplete = this->type(field.type) && isComplete;
    declaration.definition = std::move(fields);
    _tree.useType(std::move(declaration));
    return isComplete;
}

std::optional<TypeId> TreeUses::typeFrom(syntax::TypeExpr const& type)
{
    auto const* const named = std::get_if<syntax::NamedType>(&type.node);
    if (named == nullptr)
        return std::nullopt;
    auto& types = _tree.types();
    auto const* const constructor = syntax::findRow(Constructors, named->name, &ConstructorRow::name);
    if (constructor != nullptr && named->arguments.size() == 1)
        return typeFrom(*named->arguments.front()).transform([&](TypeId part) {
            return types.intern(constructor->make(part));
        });
    if (!named->arguments.empty())
        return std::nullopt;
    if (auto const primitive = primitiveNamed(named->name))
        return types.intern(typedtree::PrimitiveType { *primitive });
    return types.intern(
        typedtree::NamedType { .module = std::string { BuiltinModule }, .name = named->name });
}

} // namespace endo::frontend
