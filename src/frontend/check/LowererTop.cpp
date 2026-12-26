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
            // A pattern with several names keeps its conditions, see liftConditions().
            if (info.isMutable)
                info.clauses = &binding.clauses;
            if (let.visibility == syntax::Visibility::Exported)
                info.exportedAs = std::get<syntax::NamePattern>(name.node).name;
            if (_file.resolved.bindings.at(number).kind != BindingKind::Function)
                return;
            info.arity = _file.resolved.bindings.at(number).arity;
            info.fixedArguments = fixedArgumentsOf(binding.parameters);
        });
}

void Lowerer::declareType(syntax::Stmt const& statement,
                          syntax::TypeDecl const& type,
                          std::string const& module)
{
    auto const name = module + type.name.name;
    _conditions.emplace(name, conditionsOf(type));
    if (std::holds_alternative<syntax::AliasDecl>(type.definition))
        return; // The types of the tree do not mention it.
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
    if (auto const* const record = std::get_if<typedtree::RecordDecl>(&declaration->definition))
        addFields(record->fields);
    else if (auto const* const choice = std::get_if<typedtree::UnionDecl>(&declaration->definition))
        for (auto const& each: choice->cases)
            addFields(each.fields);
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
    if (_part != nullptr && _part->role != syntax::PartRole::Statement)
    {
        lowerBareValue(*node.expr);
        return;
    }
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
        auto const* const topLevel = topLevelOf(binding.target->id);
        if (topLevel != nullptr
            && _file.resolved.bindings.at(std::to_underlying(topLevel->binding)).kind
                   == BindingKind::Function)
        {
            topFunction(let, binding, *topLevel);
        }
        else
        {
            auto ending =
                std::vector<std::pair<syntax::Pattern const*, std::optional<typedtree::BindingId>>> {};
            for (auto const* const name: namesOf(*binding.target))
                if (endOf(*name))
                    ending.emplace_back(name, addTopFlag(*name));
            topValue(let, binding, let.bindings.size() == 1 ? statement.range : binding.range);
            if (let.kind == syntax::LetKind::Use && ending.empty())
                closeAtEnd(*binding.target, std::nullopt);
            for (auto const& [name, flag]: ending)
                closeAtEnd(*name, flag);
        }
    }
}

void Lowerer::closeAtEnd(syntax::Pattern const& target, std::optional<typedtree::BindingId> when)
{
    auto const close = _uses.closingFunctionOf(typeOf(target));
    auto const* const topLevel = topLevelOf(target.id);
    if (!close || topLevel == nullptr)
        notSupported(target.range, not_lowered::UseOfParts);
    else if (_file.resolved.kind == typedtree::FileKind::Module)
        notSupported(target.range, not_lowered::ModuleUse);
    else
        _cleanup.push_back({ .binding = topLevel->binding, .close = *close, .when = when });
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
    auto const* const placeholder = wholePlaceholderLambda(binding);
    auto parts =
        whole == nullptr ? partsOf(binding) : partsOf(std::get<syntax::Lambda>(whole->node), &binding);
    if (placeholder != nullptr)
        parts.body = std::get<syntax::PlaceholderLambda>(placeholder->node).body.get();
    leaveOut(clausesOf(parts));
    auto parameters = bindParameters(parts.parameters);
    auto const& own = _file.resolved.bindings.at(std::to_underlying(target.binding));
    for (auto const& [index, parameter]: std::views::enumerate(parameters.params))
        if (typeAs<typedtree::FunctionType>(parameter.type) != nullptr)
            if (auto const needs = conditionFunction(
                    {}, typedtree::conditionOfParameter(own.name, static_cast<std::size_t>(index))))
                _body.functionNeeds.emplace(parameter.local, *needs);
    if (placeholder != nullptr)
    {
        auto const* const function = typeAs<typedtree::FunctionType>(typeOf(*binding.target));
        auto const type = function == nullptr ? _unit : function->parameter;
        parameters.params.push_back({ .local = newLocal(type), .name = {}, .type = type });
        _placeholders.push_back(parameters.params.back().local);
    }
    auto const result = resultOf(typeOf(*binding.target), parameters.params.size());
    auto const body = within({ .target = {}, .type = result }, [&] {
        if (placeholder != nullptr)
            return lower(*parts.body, Position::Tail);
        return functionBody(parameters, parts, result);
    });
    if (placeholder != nullptr)
        _placeholders.pop_back();

    auto lowered = typedtree::Function { .params = std::move(parameters.params),
                                         .body = body,
                                         .captures = {},
                                         .notChecked = notCheckedIn(_body.frames.front()),
                                         .group = {} };
    if (let.recursion == syntax::Recursion::Recursive && let.bindings.size() > 1)
        if (auto const* const first = targetOf(let.bindings.front().target->id))
            lowered.group = std::get<TopLevelRef>(*first).binding;
    auto const& known = _file.resolved.bindings.at(std::to_underlying(target.binding));
    _tree.addBinding({ .name = nameInTree(known),
                       .type = typeOf(*binding.target),
                       .generics = genericsOf(binding.target->id),
                       .outlivesCommand = outlivesCommand(),
                       .isPrivate = known.visibility == syntax::Visibility::Private,
                       .definition = std::move(lowered) });
    _body = std::move(outside);
}

void Lowerer::addTopValue(syntax::Let const& let, syntax::Pattern const& name)
{
    auto const& known =
        _file.resolved.bindings.at(std::to_underlying(std::get<TopLevelRef>(*targetOf(name.id)).binding));
    if (!_uses.type(typeOf(name)))
        notSupported(name.range, not_lowered::BuiltinTypes);
    _tree.addBinding({ .name = known.name,
                       .type = typeOf(name),
                       .generics = genericsOf(name.id),
                       .isMutable = let.kind == syntax::LetKind::Mutable,
                       .outlivesCommand = outlivesCommand(),
                       .isPrivate = known.visibility == syntax::Visibility::Private,
                       .definition = typedtree::Value {} });
}

void Lowerer::topValue(syntax::Let const& let, syntax::Binding const& binding, SourceRange range)
{
    auto const value = rightSide(binding);
    auto const& target = *binding.target;
    auto const isExported = let.visibility == syntax::Visibility::Exported;
    auto const initialise = [&](syntax::Pattern const& name, ExprId content, SourceRange place) {
        addTopValue(let, name);
        auto const number = std::get<TopLevelRef>(*targetOf(name.id)).binding;
        return add(typedtree::InitTopLevelExpr { number }, _unit, place, { content });
    };
    // The pattern of a case has a target too.
    if (topLevelOf(target.id) != nullptr)
    {
        _main.push_back(initialise(target, value, range));
        if (isExported && std::holds_alternative<syntax::NamePattern>(target.node))
            _main.push_back(setVariable(*topLevelOf(target.id), typeOf(target), range, Position::Inner));
        return;
    }

    // All names get their values in the arm of one `match`.
    auto names = PatternNames { .areCopies = true, .only = {}, .copies = {}, .locals = {} };
    auto const parts = pattern(target, names);
    // In the order of their numbers, which is that of the source; in the tree, `as` comes first.
    auto const found = namesOf(target);
    auto statements = std::vector<ExprId> {};
    for (auto const* const name: found)
    {
        auto const local = names.locals.at(std::get<syntax::NamePattern>(name->node).name);
        statements.push_back(initialise(*name, localAt(local, name->range), name->range));
    }
    if (statements.empty())
        statements.push_back(unitAt(range));
    auto const last = statements.back();
    statements.pop_back();
    _main.push_back(takeApart(value, parts, behind(std::move(statements), last), range));
    if (isExported)
        for (auto const* const name: found)
            _main.push_back(setVariable(*topLevelOf(name->id), typeOf(*name), range, Position::Inner));
}

ExprId Lowerer::setVariable(TopLevelRef target, TypeId type, SourceRange range, Position position)
{
    auto const value = add(typedtree::TopLevelExpr { .target = target, .typeArguments = {} }, type, range);
    return setVariable(_topLevel.at(std::to_underlying(target.binding)).exportedAs, value, range, position);
}

ExprId Lowerer::setVariable(std::string name, ExprId value, SourceRange range, Position position)
{
    auto const text =
        add(typedtree::StringExpr { std::move(name) }, primitive(typedtree::Primitive::Str), range);
    // The environment has only texts; the name itself keeps its type.
    auto const content = toText(value, range, Position::Inner);
    return callBuiltin("Env.set", {}, { text, content }, _unit, range, position);
}

} // namespace endo::frontend
