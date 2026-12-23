// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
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

    [[nodiscard]] std::size_t typeParameterCount(syntax::TypeDecl const& type)
    {
        return static_cast<std::size_t>(
            std::ranges::count_if(type.parameters, [](syntax::TypeParameter const& parameter) {
                return parameter.type == nullptr;
            }));
    }
} // namespace

void Inferrer::declareTypes()
{
    declareBuiltinRecords();
    auto const& statements = _file.file.statements;
    forEachType(statements, {}, [&](syntax::TypeDecl const& type, TypeName const& name) {
        if (std::holds_alternative<syntax::RecordDecl>(type.definition))
            _declared.addName(name, typeParameterCount(type));
    });
    _typeUse = TypeUse::Declare;
    forEachType(statements, {}, [&](syntax::TypeDecl const& type, TypeName const& name) {
        if (auto const* const record = std::get_if<syntax::RecordDecl>(&type.definition))
            declareRecord(type, *record, name);
    });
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
    auto& known = _typeVariables.emplace_back();
    for (auto const& parameter: type.parameters)
        if (!parameter.type)
        {
            variables.push_back(_unifier.rigid(_level, parameter.name));
            known.insert_or_assign(parameter.name, variables.back());
        }
    return variables;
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
        types.push_back(_unifier.function(self, typeFrom(*field.type)));
    _typeVariables.pop_back();
    --_level;

    auto declared = DeclaredRecord {
        .name = name, .origin = TypeOrigin::Program, .parameters = variables.size(), .fields = {}
    };
    for (auto const& [field, fieldType]: std::views::zip(record.fields, types))
        declared.fields.push_back({ .name = field.name, .type = _unifier.generalise(fieldType, _level) });
    _declared.add(std::move(declared));
}

void Inferrer::visit(syntax::Stmt const& statement, syntax::TypeDecl const& type)
{
    auto const* const record = std::get_if<syntax::RecordDecl>(&type.definition);
    if (record == nullptr)
    {
        notSupported(statement.range, not_supported::OwnTypes);
        return;
    }

    // The types are known from declareTypes(). This looks at their conditions, which can use the functions in
    // front of the declaration, and reports the errors.
    deeper([&] {
        auto const variables = enterTypeParameters(type);
        auto const self = _unifier.named({ .module = {}, .name = _modulePath + type.name.name }, variables);
        for (auto const& field: record->fields)
            std::ignore = typeFrom(*field.type);
        if (type.condition)
            checkCondition(*type.condition, "self", self);
        reportUndeclared(type);
        _typeVariables.pop_back();
    });
}

void Inferrer::reportUndeclared(syntax::TypeDecl const& type)
{
    auto const& known = _typeVariables.back();
    for (auto const& [name, variable]: known)
        if (!std::ranges::contains(type.parameters, name, &syntax::TypeParameter::name))
        {
            _errors.report(type.name.range,
                           std::format("'{}' does not declare the type variable '{}", type.name.name, name),
                           std::format("write type {}<'{}>", type.name.name, name));
            return;
        }
}

} // namespace endo::frontend
