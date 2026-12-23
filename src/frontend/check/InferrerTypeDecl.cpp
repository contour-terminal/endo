// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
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
    declareBuiltinRecords();
    declareImports();
    auto const& statements = _file.file.statements;
    forEachType(statements, {}, [&](syntax::TypeDecl const& type, TypeName const& name) {
        _declared.addName(name, parametersOf(type, [&](auto const&) { return _unifier.any(); }));
    });
    _typeUse = TypeUse::Declare;
    // Only now, since the type of a value can be one of these types.
    forEachType(statements, {}, [&](syntax::TypeDecl const& type, TypeName const& name) {
        std::ignore = enterTypeParameters(type);
        _declared.addName(name, parametersOf(type, [&](syntax::TypeParameter const& parameter) {
                              return _tickNames.back().values.at(parameter.name);
                          }));
        _tickNames.pop_back();
    });
    auto aliases = std::vector<std::pair<syntax::TypeDecl const*, DeclaredAlias>> {};
    forEachType(statements, {}, [&](syntax::TypeDecl const& type, TypeName const& name) {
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

std::vector<TermId> Inferrer::enterTypeParameters(syntax::TypeDecl const& type)
{
    auto variables = std::vector<TermId> {};
    auto& known = _tickNames.emplace_back(TickNames { .level = _level, .types = {}, .values = {} });
    for (auto const& parameter: type.parameters)
    {
        if (parameter.type)
        {
            known.values.insert_or_assign(parameter.name, typeFrom(*parameter.type));
            continue;
        }
        variables.push_back(_unifier.rigid(_level, parameter.name));
        known.types.insert_or_assign(parameter.name, variables.back());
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
    // circles.
    auto known = std::set<TypeName> {};
    for (auto const& [type, alias]: aliases)
        known.insert(alias.name);
    auto const isReady = [&](std::pair<syntax::TypeDecl const*, DeclaredAlias> const& each) {
        return std::ranges::none_of(
            _unifier.partsFirst(_unifier.part(each.second.base.type, 1)), [&](TermId part) {
                return _unifier.kind(part) == TermKind::Named && known.contains(_unifier.nameOf(part));
            });
    };
    while (!aliases.empty())
    {
        auto const next = std::ranges::find_if(aliases, isReady);
        if (next != aliases.end())
        {
            known.erase(next->second.name);
            _declared.add(std::move(next->second));
            aliases.erase(next);
            continue;
        }
        _errors.report(aliases.front().first->name.range,
                       std::format("the type '{}' is made of itself", aliases.front().first->name.name),
                       "use a union, whose cases can hold values of the same type");
        return; // Without a declaration, a type is equal only to itself, and nothing looks into it.
    }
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
