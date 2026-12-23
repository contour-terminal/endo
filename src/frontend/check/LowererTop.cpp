// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <variant>

#include <frontend/check/FileNames.hpp>
#include <frontend/check/Lowerer.hpp>

/// The top level.
namespace endo::frontend
{

namespace
{
    /// @return The `fun` that is the whole right side of a definition, or null.
    [[nodiscard]] syntax::Lambda const* wholeLambda(syntax::Binding const& binding)
    {
        auto const* body = binding.body.get();
        while (auto const* const paren = std::get_if<syntax::Paren>(&body->node))
            body = paren->inner.get();
        return binding.parameters.empty() ? std::get_if<syntax::Lambda>(&body->node) : nullptr;
    }
} // namespace

void Lowerer::collectTopLevel(std::span<syntax::StmtPtr const> statements, std::string const& module)
{
    for (auto const& statement: statements)
    {
        if (auto const* const inner = std::get_if<syntax::ModuleDecl>(&statement->node))
            collectTopLevel(statementsOf(*inner), std::format("{}{}.", module, inner->name.name));
        else if (auto const* const let = std::get_if<syntax::Let>(&statement->node))
            collect(*let);
        else if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
            declareType(*statement, *type, module);
        else if (auto const* const import = std::get_if<syntax::ImportStmt>(&statement->node))
            useModule(*import);
    }
}

void Lowerer::collect(syntax::Let const& let)
{
    for (auto const& binding: let.bindings)
        syntax::forEachName(*binding.target, [&](syntax::Pattern const& name) {
            auto const* const target = targetOf(name.id);
            if (target == nullptr || !std::holds_alternative<TopLevelRef>(*target))
                return;
            auto const number = std::to_underlying(std::get<TopLevelRef>(*target).binding);
            auto& info = _topLevel.at(number);
            info.isMutable = let.kind == syntax::LetKind::Mutable;
            if (_file.resolved.bindings.at(number).kind != BindingKind::Function)
                return;
            auto const* const whole = wholeLambda(binding);
            auto const& parameters = whole == nullptr ? binding.parameters : whole->parameters;
            info.arity = static_cast<uint32_t>(parameters.size());
            info.fixedArguments = fixedArgumentsOf(parameters);
        });
}

void Lowerer::declareType(syntax::Stmt const& statement,
                          syntax::TypeDecl const& type,
                          std::string const& module)
{
    if (std::holds_alternative<syntax::AliasDecl>(type.definition))
        return; // The types of the tree do not mention it.
    auto const name = module + type.name.name;
    auto declaration = _declarations.declarationOf({ .module = _declarations.ownModule(), .name = name });
    if (!declaration)
    {
        notSupported(statement.range, not_lowered::LargeTypes);
        return;
    }

    auto const addFields = [&](std::vector<typedtree::Field> const& fields) {
        for (auto const& field: fields)
            if (!_uses.type(field.type))
                notSupported(statement.range, not_lowered::BuiltinTypes);
    };
    auto const isConditioned = [](syntax::FieldDecl const& field) {
        return hasCondition(*field.type);
    };
    if (type.condition)
        _conditions.emplace(name, std::string {});
    if (auto const* const record = std::get_if<syntax::RecordDecl>(&type.definition))
    {
        addFields(std::get<typedtree::RecordDecl>(declaration->definition).fields);
        if (std::ranges::any_of(record->fields, isConditioned))
            _conditions.emplace(name, std::string {});
    }
    else if (auto const* const cases = std::get_if<syntax::UnionDecl>(&type.definition))
    {
        for (auto const& each: std::get<typedtree::UnionDecl>(declaration->definition).cases)
            addFields(each.fields);
        for (auto const& each: cases->cases)
            if (std::ranges::any_of(each.parts, isConditioned))
                _conditions.emplace(name, each.name.name);
    }
    _tree.addTypeDecl(*std::move(declaration));
}

void Lowerer::useModule(syntax::ImportStmt const& node)
{
    // One that could not be loaded has been reported.
    if (auto const known = _imported.find(node.module.name); known != _imported.end())
        _tree.useModule(known->second->name);
}

void Lowerer::lowerTop(std::span<syntax::StmtPtr const> statements)
{
    for (auto const& statement: statements)
        std::visit([&](auto const& node) { top(*statement, node); }, statement->node);
}

void Lowerer::top(syntax::Stmt const& statement, syntax::ExprStmt const& node)
{
    if (_file.resolved.withoutEffect.contains(node.expr->id))
        return;
    auto const value = lower(*node.expr);
    auto const type = _tree.expr(value).type;
    if (type == _unit)
    {
        _main.push_back(value);
        return;
    }
    auto const ignored =
        add(typedtree::LetExpr { .local = newLocal(type), .name = {} }, _unit, statement.range, { value });
    _main.push_back(behind({ ignored }, unitAt(statement.range)));
}

void Lowerer::top(syntax::Stmt const& /*statement*/, syntax::ModuleDecl const& module)
{
    lowerTop(statementsOf(module));
}

void Lowerer::top(syntax::Stmt const& statement, syntax::Let const& let)
{
    for (auto const& binding: let.bindings)
    {
        auto const* const target = targetOf(binding.target->id);
        auto const* const topLevel = target == nullptr ? nullptr : std::get_if<TopLevelRef>(target);
        if (topLevel != nullptr
            && _file.resolved.bindings.at(std::to_underlying(topLevel->binding)).kind
                   == BindingKind::Function)
            topFunction(let, binding, *topLevel);
        else
            topValue(let, binding, let.bindings.size() == 1 ? statement.range : binding.range);
        if (let.kind == syntax::LetKind::Use)
            closeAtEnd(*binding.target);
    }
}

void Lowerer::closeAtEnd(syntax::Pattern const& target)
{
    auto const close = _uses.closingFunctionOf(typeOf(target.id));
    if (!close || !std::holds_alternative<syntax::NamePattern>(target.node))
        notSupported(target.range, not_lowered::UnnamedUse);
    else if (_file.resolved.kind == typedtree::FileKind::Module)
        notSupported(target.range, not_lowered::ModuleUse);
    else
        _cleanup.push_back(
            { .binding = std::get<TopLevelRef>(*targetOf(target.id)).binding, .close = *close });
}

std::vector<typedtree::Generic> Lowerer::genericsOf(syntax::NodeId name) const
{
    auto generics = std::vector<typedtree::Generic> {};
    if (auto const known = _file.generics.find(name); known != _file.generics.end())
        for (auto const& limits: known->second.limits)
            generics.push_back(genericFrom(limits));
    return generics;
}

void Lowerer::topFunction(syntax::Let const& let, syntax::Binding const& binding, TopLevelRef target)
{
    auto outside = std::exchange(_body, {});
    _body.frames.emplace_back();
    auto const* const whole = wholeLambda(binding);
    auto const& bodyExpr = whole == nullptr ? *binding.body : *whole->body;
    leaveOut(binding.clauses);
    leaveOutCondition(binding.type);
    auto parameters = bindParameters(whole == nullptr ? binding.parameters : whole->parameters);
    if (whole != nullptr)
        leaveOutCondition(whole->type);
    auto const result = resultOf(typeOf(binding.target->id), parameters.params.size());
    auto const body =
        within({ .target = {}, .type = result }, [&] { return functionBody(parameters, bodyExpr); });

    auto function = typedtree::Function { .params = std::move(parameters.params),
                                          .body = body,
                                          .captures = {},
                                          .notChecked = clausesOf(_body.frames.front()),
                                          .group = {} };
    if (let.recursion == syntax::Recursion::Recursive && let.bindings.size() > 1)
        if (auto const* const first = targetOf(let.bindings.front().target->id))
            function.group = std::get<TopLevelRef>(*first).binding;
    auto const& known = _file.resolved.bindings.at(std::to_underlying(target.binding));
    _tree.addBinding({ .name = known.name,
                       .type = typeOf(binding.target->id),
                       .generics = genericsOf(binding.target->id),
                       .isPrivate = known.visibility == syntax::Visibility::Private,
                       .definition = std::move(function) });
    _body = std::move(outside);
}

void Lowerer::addTopValue(syntax::Let const& let, syntax::Pattern const& name)
{
    auto const& known =
        _file.resolved.bindings.at(std::to_underlying(std::get<TopLevelRef>(*targetOf(name.id)).binding));
    if (!_uses.type(typeOf(name.id)))
        notSupported(name.range, not_lowered::BuiltinTypes);
    _tree.addBinding({ .name = known.name,
                       .type = typeOf(name.id),
                       .generics = genericsOf(name.id),
                       .isMutable = let.kind == syntax::LetKind::Mutable,
                       .isPrivate = known.visibility == syntax::Visibility::Private,
                       .definition = typedtree::Value {} });
}

void Lowerer::topValue(syntax::Let const& let, syntax::Binding const& binding, SourceRange range)
{
    leaveOutCondition(binding.type);
    auto const value = lower(*binding.body);
    auto const& target = *binding.target;
    auto const isExported = let.visibility == syntax::Visibility::Exported;
    auto const initialise = [&](syntax::Pattern const& name, ExprId content, SourceRange place) {
        addTopValue(let, name);
        auto const number = std::get<TopLevelRef>(*targetOf(name.id)).binding;
        return add(typedtree::InitTopLevelExpr { number }, _unit, place, { content });
    };
    if (std::holds_alternative<syntax::NamePattern>(target.node))
    {
        _main.push_back(initialise(target, value, range));
        if (isExported)
            exportVariable(target, range);
        return;
    }

    // All names get their values in the arm of one `match`.
    auto names = PatternNames { .areCopies = true, .only = {}, .copies = {}, .locals = {} };
    auto const parts = pattern(target, names);
    auto statements = std::vector<ExprId> {};
    for (auto const& [name, local]: names.copies)
        statements.push_back(initialise(*name, localAt(local, name->range), name->range));
    if (statements.empty())
        statements.push_back(unitAt(range));
    auto const last = statements.back();
    statements.pop_back();
    _main.push_back(takeApart(value, parts, behind(std::move(statements), last), range));
    if (isExported)
        for (auto const& [name, local]: names.copies)
            exportVariable(*name, range);
}

void Lowerer::exportVariable(syntax::Pattern const& name, SourceRange range)
{
    auto const text = add(typedtree::StringExpr { std::get<syntax::NamePattern>(name.node).name },
                          primitive(typedtree::Primitive::Str),
                          name.range);
    auto const value = add(
        typedtree::TopLevelExpr { .target = std::get<TopLevelRef>(*targetOf(name.id)), .typeArguments = {} },
        typeOf(name.id),
        name.range);
    _main.push_back(callBuiltin("Env.set", {}, { text, value }, _unit, range, Position::Inner));
}

} // namespace endo::frontend
