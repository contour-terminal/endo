// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Inferrer.hpp>

/// Type declarations.
namespace endo::frontend
{

namespace
{
    /// How many cases a union can have. A value has one byte for the number of its case, and one number
    /// stands for none.
    constexpr auto MostCases = std::size_t { 255 };

    /// Calls a function for each type declaration in a list of statements, also in inline modules.
    /// @param prefix The inline modules around it, each with a dot behind it.
    template <typename Visit>
    void forEachType(std::vector<syntax::StmtPtr> const& statements,
                     std::string const& prefix,
                     Visit const& visit)
    {
        for (auto const& statement: statements)
        {
            if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
                visit(*type, TypeName { .module = {}, .name = prefix + type->name.name });
            else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                    forEachType(block->statements, prefix + module->name.name + ".", visit);
        }
    }

    /// @param typeOf Gives the type of a parameter that stands for a value.
    template <typename TypeOf>
    [[nodiscard]] TypeParameters parametersOf(syntax::TypeDecl const& type, TypeOf const& typeOf)
    {
        return type.parameters | std::views::transform([&](syntax::TypeParameter const& parameter) {
                   return parameter.type ? std::optional { typeOf(parameter) } : std::nullopt;
               })
               | std::ranges::to<TypeParameters>();
    }

    /// Calls a function for each type that is written in a declaration.
    template <typename Visit>
    void forEachPart(syntax::TypeDecl const& type, Visit const& visit)
    {
        if (auto const* const record = std::get_if<syntax::RecordDecl>(&type.definition))
            for (auto const& field: record->fields)
                visit(*field.type);
        if (auto const* const choice = std::get_if<syntax::UnionDecl>(&type.definition))
            for (auto const& each: choice->cases)
                for (auto const& part: each.parts)
                    visit(*part.type);
        if (auto const* const alias = std::get_if<syntax::AliasDecl>(&type.definition))
            visit(*alias->type);
    }
} // namespace

void Inferrer::declareTypes()
{
    // A built-in type without visible parts can have parameters, each of which stands for a type.
    for (auto const& type: _catalogue.types())
        if (type.parameters > 0)
            _declared.addName({ .module = std::string { BuiltinModule }, .name = type.name },
                              TypeParameters(type.parameters));
    declareBuiltinRecords();
    declareBuiltinUnions();
    declareImports();
    auto const& statements = _file.file.statements;
    auto declarations = std::set<syntax::TypeDecl const*> {};
    forEachType(statements, {}, [&](syntax::TypeDecl const& type, TypeName const& name) {
        // Of two types with one name, only the first one counts.
        if (_declared.parametersOf(name) == nullptr)
        {
            declarations.insert(&type);
            _declared.addName(name, parametersOf(type, [&](auto const&) { return _unifier.any(); }));
        }
    });
    _typeUse = TypeUse::Declare;
    // Only now, since the type of a value can be one of these types.
    forEachType(statements, {}, [&](syntax::TypeDecl const& type, TypeName const& name) {
        if (!declarations.contains(&type))
            return;
        std::ignore = enterTypeParameters(type);
        _declared.addName(name, parametersOf(type, [&](syntax::TypeParameter const& parameter) {
                              return _tickNames.back().values.at(parameter.name);
                          }));
        _tickNames.pop_back();
    });
    auto aliases = std::vector<std::pair<syntax::TypeDecl const*, DeclaredAlias>> {};
    forEachType(statements, {}, [&](syntax::TypeDecl const& type, TypeName const& name) {
        if (!declarations.contains(&type))
            return;
        if (auto const* const record = std::get_if<syntax::RecordDecl>(&type.definition))
            declareRecord(type, *record, name);
        if (auto const* const choice = std::get_if<syntax::UnionDecl>(&type.definition))
            declareUnion(type, *choice, name);
        if (auto const* const alias = std::get_if<syntax::AliasDecl>(&type.definition))
            aliases.emplace_back(&type, aliasFrom(type, *alias, name));
    });
    addAliases(std::move(aliases));
    _typeUse = TypeUse::Check;
    _declared.findLimits(_unifier);
    auto const growing = _declared.findGrowing(_unifier);
    forEachType(statements, {}, [&](syntax::TypeDecl const& type, TypeName const& name) {
        if (declarations.contains(&type) && growing.contains(name))
            _errors.report(type.name.range,
                           std::format("the type '{}' has itself inside with larger and larger arguments, "
                                       "which is not supported yet",
                                       type.name.name),
                           "give it its own type parameters there, or types without any");
    });
}

void Inferrer::declareBuiltinRecords()
{
    for (auto const& type: _catalogue.types())
    {
        auto const* const record = type.declaration == nullptr
                                       ? nullptr
                                       : std::get_if<syntax::RecordDecl>(&type.declaration->definition);
        if (record == nullptr)
            continue;
        auto const name = TypeName { .module = std::string { BuiltinModule }, .name = type.name };
        auto const self = _unifier.named(name, {});
        auto declared = DeclaredRecord { .name = name, .origin = TypeOrigin::BuiltIn, .fields = {} };
        for (auto const& field: record->fields)
        {
            // The fields of a built-in record have types without arguments; a test makes sure of it.
            auto const* const named = std::get_if<syntax::NamedType>(&field.type->node);
            if (named == nullptr || !named->arguments.empty())
                continue;
            auto const fieldPrimitive = primitiveNamed(named->name);
            auto const fieldType =
                fieldPrimitive
                    ? primitive(*fieldPrimitive)
                    : _unifier.named({ .module = std::string { BuiltinModule }, .name = named->name }, {});
            declared.fields.push_back(
                { .name = field.name,
                  .type = { .type = _unifier.function(self, fieldType), .variables = {} } });
        }
        _declared.add(std::move(declared));
    }
}

void Inferrer::declareBuiltinUnions()
{
    for (auto const& type: _catalogue.types())
    {
        auto const* const choice = type.declaration == nullptr
                                       ? nullptr
                                       : std::get_if<syntax::UnionDecl>(&type.declaration->definition);
        if (choice == nullptr)
            continue;
        auto const name = TypeName { .module = std::string { BuiltinModule }, .name = type.name };
        auto const self = InferredScheme { .type = _unifier.named(name, {}), .variables = {} };
        // The cases of a built-in union hold nothing; a test makes sure of it.
        auto cases = choice->cases | std::views::transform([&](auto const& each) {
                         return DeclaredCase { .name = each.name.name, .parts = {}, .make = self };
                     })
                     | std::ranges::to<std::vector>();
        _declared.add(DeclaredUnion { .name = name, .cases = std::move(cases) });
    }
}

std::vector<TermId> Inferrer::enterTypeParameters(syntax::TypeDecl const& type)
{
    auto variables = std::vector<TermId> {};
    _tickNames.push_back({ .level = _level, .types = {}, .values = {} });
    for (auto const& parameter: type.parameters)
    {
        if (parameter.type)
        {
            // A value in the type can have definitions, which move _tickNames.
            auto const valueType = typeFrom(*parameter.type);
            _tickNames.back().values.insert_or_assign(parameter.name, valueType);
            continue;
        }
        variables.push_back(_unifier.rigid(_level, parameter.name));
        _tickNames.back().types.insert_or_assign(parameter.name, variables.back());
    }
    return variables;
}

TermId Inferrer::partOf(TermId self, syntax::TypeExpr const& part)
{
    return _unifier.function(self, typeFrom(part));
}

void Inferrer::declareUnion(syntax::TypeDecl const& type,
                            syntax::UnionDecl const& cases,
                            TypeName const& name)
{
    /// The types of a case.
    struct CaseTypes
    {
        std::vector<TermId> parts; ///< See DeclaredField::type.
        TermId make;               ///< See DeclaredCase::make.
    };

    if (cases.cases.size() > MostCases)
        _errors.report(cases.cases[MostCases].name.range,
                       std::format("the type '{}' has more than {} cases, which is not supported yet",
                                   type.name.name,
                                   MostCases),
                       "divide them among several types, or use a number");

    ++_level;
    auto const self = _unifier.named(name, enterTypeParameters(type));
    auto types = std::vector<CaseTypes> {};
    for (auto const& each: cases.cases)
    {
        auto parts = std::vector<TermId> {};
        for (auto const& part: each.parts)
            parts.push_back(partOf(self, *part.type));
        auto held = std::vector<TermId> {};
        for (auto const part: parts)
            held.push_back(_unifier.part(part, 1));
        auto make = self;
        if (!held.empty())
            make = _unifier.function(
                held.size() == 1 ? held.front() : _unifier.make(TermKind::Tuple, std::move(held)), self);
        types.push_back({ .parts = std::move(parts), .make = make });
    }
    _tickNames.pop_back();
    --_level;

    auto declared = DeclaredUnion { .name = name, .cases = {} };
    for (auto const& [each, caseTypes]: std::views::zip(cases.cases, types))
    {
        auto parts = std::vector<DeclaredField> {};
        for (auto const& [part, partType]: std::views::zip(each.parts, caseTypes.parts))
            parts.push_back({ .name = part.name, .type = _unifier.generalise(partType, _level) });
        declared.cases.push_back({ .name = each.name.name,
                                   .parts = std::move(parts),
                                   .make = _unifier.generalise(caseTypes.make, _level) });
    }
    _declared.add(std::move(declared));
}

DeclaredAlias Inferrer::aliasFrom(syntax::TypeDecl const& type,
                                  syntax::AliasDecl const& alias,
                                  TypeName const& name)
{
    ++_level;
    auto const self = _unifier.named(name, enterTypeParameters(type));
    auto const base = partOf(self, *alias.type);
    auto const value = _unifier.part(base, 1);
    auto const make = _unifier.function(value, self);
    auto const tryToMake = _unifier.function(value, _unifier.make(TermKind::Option, { self }));
    _tickNames.pop_back();
    --_level;
    return { .name = name,
             .base = _unifier.generalise(base, _level),
             .make = _unifier.generalise(make, _level),
             .tryToMake = _unifier.generalise(tryToMake, _level) };
}

void Inferrer::addAliases(std::vector<std::pair<syntax::TypeDecl const*, DeclaredAlias>> aliases)
{
    // One after the other is added, once all that it is made of are there. What is left goes round in
    // circles or is made of what does so.
    auto indices = std::map<TypeName, std::size_t> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, aliases.size()))
        indices.emplace(aliases[index].second.name, index);
    auto parts = std::vector<std::set<std::size_t>>(aliases.size());
    auto users = std::vector<std::vector<std::size_t>>(aliases.size());
    auto ready = std::vector<std::size_t> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, aliases.size()))
    {
        for (auto const part: _unifier.partsFirst(_unifier.part(aliases[index].second.base.type, 1)))
            if (_unifier.kind(part) == TermKind::Named)
                if (auto const known = indices.find(_unifier.nameOf(part)); known != indices.end())
                    if (parts[index].insert(known->second).second)
                        users[known->second].push_back(index);
        if (parts[index].empty())
            ready.push_back(index);
    }
    auto left = indices;
    while (!ready.empty())
    {
        auto const index = ready.back();
        ready.pop_back();
        for (auto const user: users[index])
            if (parts[user].erase(index) > 0 && parts[user].empty())
                ready.push_back(user);
        auto& alias = aliases[index].second;
        left.erase(alias.name);
        _declared.add(std::move(alias));
    }
    if (left.empty())
        return;

    // Each one that is left has a part that is left, so this comes to a circle.
    auto inCircle = std::ranges::min(left | std::views::values);
    auto seen = std::set<std::size_t> {};
    while (seen.insert(inCircle).second)
        inCircle = *parts[inCircle].begin();
    auto const& name = aliases[inCircle].first->name;
    // Without a declaration, a type is equal only to itself, and nothing looks into it.
    _errors.report(name.range,
                   std::format("the type '{}' is made of itself", name.name),
                   "use a union, whose cases can hold values of the same type");
}

void Inferrer::declareRecord(syntax::TypeDecl const& type,
                             syntax::RecordDecl const& record,
                             TypeName const& name)
{
    ++_level;
    auto const variables = enterTypeParameters(type);
    auto const self = _unifier.named(name, variables);
    auto types = std::vector<TermId> {};
    for (auto const& field: record.fields)
        types.push_back(partOf(self, *field.type));
    _tickNames.pop_back();
    --_level;

    auto declared = DeclaredRecord {
        .name = name, .origin = TypeOrigin::Program, .parameters = variables.size(), .fields = {}
    };
    for (auto const& [field, fieldType]: std::views::zip(record.fields, types))
        declared.fields.push_back({ .name = field.name, .type = _unifier.generalise(fieldType, _level) });
    _declared.add(std::move(declared));
}

void Inferrer::visit(syntax::Stmt const& /*statement*/, syntax::TypeDecl const& type)
{
    // The types are known from declareTypes(). This reports the errors in them. Conditions are not looked at
    // yet.
    deeper([&] {
        _result.reported.insert_range(enterTypeParameters(type));
        forEachPart(type, [&](syntax::TypeExpr const& part) { std::ignore = typeFrom(part); });
        reportUndeclared(type);
        _tickNames.pop_back();
    });
}

void Inferrer::findClosedTypes()
{
    forEachType(_file.file.statements, {}, [&](syntax::TypeDecl const& type, TypeName const& name) {
        if (type.closing)
            _closedTypes.insert(name.name);
        if (auto const* const record = std::get_if<syntax::RecordDecl>(&type.definition))
            for (auto const& field: record->fields)
                if (field.changing)
                    _changingFields.emplace(name.name, field.name);
    });
}

void Inferrer::checkClosings()
{
    forEachType(_file.file.statements, {}, [&](syntax::TypeDecl const& type, TypeName const& name) {
        if (!type.closing)
            return;
        auto arguments = std::vector<TermId> {};
        for ([[maybe_unused]] auto const& parameter: type.parameters)
            arguments.push_back(fresh());
        check(*type.closing,
              _unifier.function(_unifier.named(name, std::move(arguments)),
                                primitive(typedtree::Primitive::Unit),
                                typedtree::Passing::Take));
    });
}

void Inferrer::reportUndeclared(syntax::TypeDecl const& type)
{
    auto const report = [&](auto const& known, std::string_view what, std::string_view suffix) {
        for (auto const& [name, variable]: known)
            if (!std::ranges::contains(type.parameters, name, &syntax::TypeParameter::name))
            {
                _errors.report(type.name.range,
                               std::format("'{}' does not declare the {} '{}", type.name.name, what, name),
                               std::format("write type {}<'{}{}>", type.name.name, name, suffix));
                return true;
            }
        return false;
    };
    if (!report(_tickNames.back().types, "type variable", ""))
        std::ignore = report(_tickNames.back().values, "value", ": bigint");
}

} // namespace endo::frontend
