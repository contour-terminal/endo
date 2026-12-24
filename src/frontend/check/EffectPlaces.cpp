// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <optional>
#include <ranges>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/SourcePosition.hpp>
#include <frontend/check/EffectPlaces.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// @return The name that an expression is; empty if it is something else.
    [[nodiscard]] std::string nameIn(syntax::Expr const& expr)
    {
        if (auto const* const name = std::get_if<syntax::Name>(&expr.node))
            return name->name;
        if (auto const* const field = std::get_if<syntax::Field>(&expr.node))
        {
            auto const base = nameIn(*field->base);
            return base.empty() ? base : base + "." + field->name;
        }
        return {};
    }
} // namespace

EffectPlaces::EffectPlaces(syntax::File const& file, typedtree::FileKind kind): _kind { kind }
{
    visitAll(file.statements, {});
}

std::string_view EffectPlaces::nameOf(syntax::NodeId definition) const
{
    auto const known = _names.find(definition);
    return known == _names.end() ? std::string_view {} : known->second;
}

WrittenFunctionType const* EffectPlaces::functionTypeAt(SourceRange const& range) const
{
    auto const known = _functionTypes.find(range);
    return known == _functionTypes.end() ? nullptr : &known->second;
}

std::string EffectPlaces::nameAt(SourceRange const& range) const
{
    auto const found = std::ranges::find(_usedNames, range, &syntax::Expr::range);
    return found == _usedNames.end() ? std::string {} : nameIn(**found);
}

EffectParameter const* EffectPlaces::parameterAt(std::string_view name, SourceRange const& place) const
{
    auto const isMeant = [&](EffectParameter const& each) {
        return each.name == name && startOf(each.scope) <= startOf(place)
               && endOf(place) <= endOf(each.scope);
    };
    auto const reversed = _parameters | std::views::reverse;
    auto const found = std::ranges::find_if(reversed, isMeant);
    return found == reversed.end() ? nullptr : &*found;
}

void EffectPlaces::visitAll(std::span<syntax::StmtPtr const> statements, std::string const& prefix)
{
    for (auto const& statement: statements)
        visit(*statement, Level::Top, prefix);
}

void EffectPlaces::visit(syntax::Stmt const& statement, Level level, std::string const& prefix)
{
    auto const reachOf = [&](syntax::Visibility visibility) {
        return level == Level::Top && _kind == typedtree::FileKind::Module
                       && visibility != syntax::Visibility::Private
                   ? Reach::Exported
                   : Reach::File;
    };
    if (auto const* const let = std::get_if<syntax::Let>(&statement.node))
    {
        auto const reach = reachOf(let->visibility);
        for (auto const& binding: let->bindings)
        {
            if (auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node))
                add(binding, prefix + name->name, reach, statement.range.column, let->kind);
            else if (reach == Reach::Exported && !binding.type)
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& each) {
                    auto const& part = std::get<syntax::NamePattern>(each.node).name;
                    _parts.push_back(
                        { .name = part, .path = prefix + part, .pattern = each.id, .range = each.range });
                });
        }
    }
    else if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement.node))
    {
        for (auto const& accessor: property->accessors)
        {
            // An accessor on a line of its own starts with `with` or `and`.
            auto const& word = accessor.function.target->range;
            auto const isFirst = &accessor == &property->accessors.front();
            auto const front = static_cast<uint32_t>(isFirst ? sizeof "with" : sizeof "and");
            auto const column = word.line == statement.range.line || word.column <= front
                                    ? statement.range.column
                                    : word.column - front;
            add(accessor.function,
                prefix + property->name.name,
                reachOf(property->visibility),
                column,
                syntax::LetKind::Plain);
        }
    }
    else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement.node))
    {
        if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
        {
            visitAll(block->statements, prefix + module->name.name + ".");
            return;
        }
    }
    else if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement.node))
    {
        addFields(*type);
    }
    visitBelow(statement);
}

template <typename Part>
void EffectPlaces::visitBelow(Part const& part)
{
    syntax::forEachChild(part, [&](auto const& child) { look(child); });
}

template <typename Node>
void EffectPlaces::look(Node const& node)
{
    if constexpr (std::is_same_v<Node, syntax::Stmt>)
    {
        visit(node, Level::Local, {});
        return;
    }
    if constexpr (std::is_same_v<Node, syntax::Expr>)
    {
        if (auto const* const lambda = std::get_if<syntax::Lambda>(&node.node))
        {
            addParameters(lambda->parameters, lambda->clauses, node.range);
            addResult(lambda->type.get());
        }
        if (std::holds_alternative<syntax::Name>(node.node)
            || std::holds_alternative<syntax::Field>(node.node))
            _usedNames.push_back(&node);
    }
    if constexpr (std::is_same_v<Node, syntax::TypeExpr>)
    {
        if (auto const* const function = std::get_if<syntax::FunctionType>(&node.node))
        {
            _functionTypes.emplace(node.range,
                                   WrittenFunctionType { .type = function,
                                                         .isResult = _results.contains(node.id),
                                                         .field = _fields.contains(node.id)
                                                                      ? _fields.at(node.id)
                                                                      : std::string {} });
            if (function->uses)
                _lists.push_back(&*function->uses);
        }
    }
    visitBelow(node);
}

void EffectPlaces::add(syntax::Binding const& binding,
                       std::string const& path,
                       Reach reach,
                       uint32_t column,
                       syntax::LetKind kind)
{
    auto const& name = std::get<syntax::NamePattern>(binding.target->node).name;
    _names.emplace(binding.target->id, name);
    _definitions.push_back(
        { .binding = &binding, .name = name, .path = path, .reach = reach, .column = column, .kind = kind });
    if (binding.clauses.uses)
        _lists.push_back(&*binding.clauses.uses);
    addParameters(binding.parameters, binding.clauses, binding.range);
    if (!binding.parameters.empty())
        addResult(binding.type.get());
}

void EffectPlaces::addParameters(std::span<syntax::Parameter const> parameters,
                                 syntax::Clauses const& clauses,
                                 SourceRange const& scope)
{
    for (auto const& parameter: parameters)
        if (auto const* const name = std::get_if<syntax::NamePattern>(&parameter.pattern->node))
            _parameters.push_back({ .name = name->name,
                                    .pattern = parameter.pattern->id,
                                    .scope = scope,
                                    .type = parameter.type.get(),
                                    .clauses = &clauses });
}

void EffectPlaces::addFields(syntax::TypeDecl const& declaration)
{
    if (auto const* const record = std::get_if<syntax::RecordDecl>(&declaration.definition))
        for (auto const& field: record->fields)
            _fields.emplace(field.type->id, field.name);
}

void EffectPlaces::addResult(syntax::TypeExpr const* type)
{
    if (type == nullptr)
        return;
    _results.insert(type->id);
    if (auto const* const conditioned = std::get_if<syntax::ConditionedType>(&type->node))
        addResult(conditioned->base.get());
}

} // namespace endo::frontend
