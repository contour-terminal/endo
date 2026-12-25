// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <iterator>
#include <ranges>
#include <set>
#include <tuple>
#include <unordered_set>
#include <variant>

#include <frontend/check/EffectWalk.hpp>
#include <frontend/check/LockLevels.hpp>
#include <frontend/check/UnionCases.hpp>
#include <frontend/syntax/LostNames.hpp>

/// Definitions, statements, and what is read off in the end.
namespace endo::frontend
{

namespace
{
    using typedtree::Effect;
    using typedtree::EffectSet;

    /// @return Whether an expression is a `fun` or a function with `_`.
    [[nodiscard]] bool isLambda(syntax::Expr const& expr)
    {
        if (auto const* const paren = std::get_if<syntax::Paren>(&expr.node))
            return isLambda(*paren->inner);
        return std::holds_alternative<syntax::Lambda>(expr.node)
               || std::holds_alternative<syntax::PlaceholderLambda>(expr.node);
    }

    [[nodiscard]] std::string nameIn(syntax::Pattern const& pattern)
    {
        auto const* const name = std::get_if<syntax::NamePattern>(&pattern.node);
        return name == nullptr ? std::string {} : name->name;
    }

    /// @return Whether a range is a part of another one.
    [[nodiscard]] bool isWithin(SourceRange const& range, SourceRange const& whole)
    {
        return std::pair { range.line, range.column } >= std::pair { whole.line, whole.column }
               && std::pair { range.endLine, range.endColumn }
                      <= std::pair { whole.endLine, whole.endColumn };
    }
} // namespace

EffectWalk::EffectWalk(TypedFile const& file,
                       Ownership const& ownership,
                       Endings const& endings,
                       Catalogue const& catalogue,
                       ModuleExports const& imported,
                       UnknownNames names):
    _file { file },
    _ownership { ownership },
    _unknownNames { names },
    _endings { endings },
    _catalogue { catalogue },
    _shapes { file, imported, _graph, names },
    _topLevel(file.resolved.bindings.size()),
    _refHolders { file,
                  imported,
                  [this](typedtree::Type const& type) {
                      auto const* const named = std::get_if<typedtree::NamedType>(&type);
                      // One that is not known can hold anything.
                      return std::holds_alternative<typedtree::RefType>(type)
                             || (named != nullptr && !_shapes.isResolved(*named));
                  } },
    _lockLevels { lockLevelsIn(file.resolved) }
{
    _refHeld = _graph.addNode();
    _graph.add(_refHeld, HeldEffects);
    for (auto const& module: imported | std::views::values)
        _modules.emplace(module->name, module.get());
    forEachType(file.resolved.file.statements, [&](std::string const& name, syntax::TypeDecl const& type) {
        if (type.collected)
            _collected.insert({ .module = {}, .name = name });
    });
    for (auto const* const module: reachableModules(imported))
        for (auto const& [name, type]: module->types)
            if (type.isCollected)
                _collected.insert({ .module = module->name, .name = name });
}

EffectsOfFile EffectWalk::run() &&
{
    auto const main = _graph.addNode();
    inBody(main, [&] {
        visitAll(_file.resolved.file.statements, Level::Top);
        return PlainShape;
    });
    _graph.solve();

    auto edgesTo = std::unordered_map<EffectNode, std::vector<EffectEdgeId>> {};
    edgesTo.try_emplace(main);
    for (auto const& body: _bodies)
        edgesTo.try_emplace(body.node);
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(_graph.edges().size())))
        if (auto const known = edgesTo.find(_graph.edges()[index].to); known != edgesTo.end())
            known->second.push_back(EffectEdgeId { index });
    _result.mismatches = mismatches();
    openUncalled();
    for (auto const& body: _bodies)
        _result.bodies.insert_or_assign(body.pattern, effectsOf(body, edgesTo.at(body.node)));
    _result.main =
        effectsOf({ .pattern = {}, .node = main, .definition = {}, .owner = {} }, edgesTo.at(main));
    _result.notKnown = _shapes.unknownPlaces();
    return std::move(_result);
}

// {{{ Helpers

std::optional<typedtree::TypeId> EffectWalk::typeOf(syntax::NodeId node) const
{
    auto const known = _file.typeOf.find(node);
    return known == _file.typeOf.end() ? std::nullopt : std::optional { known->second };
}

typedtree::Type const* EffectWalk::typeAt(syntax::NodeId node) const
{
    auto const type = typeOf(node);
    return type ? &_file.types[*type] : nullptr;
}

Target const* EffectWalk::targetOf(syntax::NodeId node) const
{
    auto const known = _file.resolved.targets.find(node);
    return known == _file.resolved.targets.end() ? nullptr : &known->second;
}

std::vector<uint32_t> EffectWalk::variablesOf(syntax::NodeId pattern) const
{
    auto const known = _file.generics.find(pattern);
    return known == _file.generics.end() ? std::vector<uint32_t> {} : known->second.variables;
}

void EffectWalk::within(EffectNode body, std::function<void()> const& visit)
{
    auto const around = std::exchange(_here, body);
    // Only what the prompt runs can have a function that does more than it declares: elsewhere, that is an
    // error.
    auto const isCode = _file.resolved.kind == typedtree::FileKind::Session && !_graph.isFixed(body);
    auto const codeAround = _shapes.codeAround(isCode ? body : _shapes.codeAround());
    visit();
    _here = around;
    std::ignore = _shapes.codeAround(codeAround);
}

void EffectWalk::count(EffectNode effects, CauseKind kind, std::string name, SourceRange range)
{
    if (effects == NoEffects)
        return;
    _shapes.connect({ .from = effects,
                      .to = _here,
                      .kind = EffectEdgeKind::Call,
                      .place = _shapes.addPlace({ .range = range, .kind = kind, .name = std::move(name) }) });
}

void EffectWalk::countEffects(
    EffectSet effects, CauseKind kind, std::string name, SourceRange range, EffectCount count)
{
    if (effects.empty())
        return;
    auto const node = _graph.addNode();
    _graph.add(node, effects, count);
    this->count(node, kind, std::move(name), range);
}

void EffectWalk::countEnding(std::unordered_map<syntax::NodeId, EndingOf> const& endings,
                             syntax::NodeId node,
                             CauseKind kind,
                             std::string name)
{
    auto const known = endings.find(node);
    if (known == endings.end() || known->second.ending != Ending::NotShown)
        return;
    countEffects({ Effect::Diverge },
                 kind,
                 std::move(name),
                 known->second.range,
                 known->second.measure.empty() ? EffectCount::Both : EffectCount::Declared);
}

void EffectWalk::countRecursion(syntax::NodeId function, SourceRange range)
{
    if (auto const known = _endings.functions.find(function); known != _endings.functions.end())
    {
        auto const& callee = known->second.callee;
        countEnding(_endings.functions,
                    function,
                    CauseKind::Recursion,
                    callee && *callee != function ? _recursive[*callee] : std::string {});
    }
    else if (_recursive.contains(function) && !_endings.straight.contains(function))
    {
        countEffects({ Effect::Diverge }, CauseKind::Recursion, {}, range);
    }
}

ShapeId EffectWalk::join(syntax::NodeId node, std::span<std::pair<ShapeId, SourceRange> const> values)
{
    auto const all = _shapes.fresh(typeOf(node));
    for (auto const& [value, range]: values)
        _shapes.flow(value, all, range);
    return all;
}

// }}}
// {{{ Statements

void EffectWalk::visitAll(std::span<syntax::StmtPtr const> statements, Level level)
{
    for (auto const& statement: statements)
    {
        auto const around = _shapes.lookAt(statement->range);
        std::visit([&](auto const& node) { visit(*statement, node, level); }, statement->node);
        _shapes.lookAt(around);
    }
}

void EffectWalk::visit(syntax::Stmt const& /*statement*/, syntax::ExprStmt const& node, Level /*level*/)
{
    std::ignore = walk(*node.expr);
}

void EffectWalk::visit(syntax::Stmt const& /*statement*/, syntax::Let const& node, Level level)
{
    define(node, level);
}

void EffectWalk::visit(syntax::Stmt const& /*statement*/, syntax::ModuleDecl const& node, Level level)
{
    if (auto const* const block = std::get_if<syntax::Block>(&node.body->node))
        visitAll(block->statements, level);
}

void EffectWalk::visitCondition(syntax::Expr const& condition)
{
    auto const body = _shapes.limited({ .kind = EffectMismatch::Kind::Condition,
                                        .allowed = {},
                                        .taker = {},
                                        .written = {},
                                        .body = condition.range });
    // It is no function of its own: what it reads of the code around it stays there.
    within(body, [&] { std::ignore = walk(condition); });
}

void EffectWalk::visitConditions(syntax::Clauses const& clauses,
                                 std::function<std::optional<ShapeId>(syntax::Clause const&)> const& valueOf)
{
    for (auto const& clause: clauses.conditions)
    {
        _clauseValue = valueOf ? valueOf(clause) : std::nullopt;
        visitCondition(*clause.condition);
        _clauseValue.reset();
    }
}

void EffectWalk::visit(syntax::Stmt const& /*statement*/, syntax::Assert const& node, Level /*level*/)
{
    visitCondition(*node.condition);
}

void EffectWalk::visit(syntax::Stmt const& /*statement*/, syntax::Assume const& node, Level /*level*/)
{
    visitCondition(*node.condition);
}

void EffectWalk::visit(syntax::Stmt const& statement, syntax::While const& node, Level /*level*/)
{
    visitConditions(node.clauses);
    std::ignore = walk(*node.condition);
    std::ignore = walk(*node.body);
    if (_endings.loops.contains(statement.id))
        countEnding(_endings.loops, statement.id, CauseKind::Loop, {});
    else // Nothing says that it ends.
        countEffects({ Effect::Diverge }, CauseKind::Loop, {}, statement.range);
}

void EffectWalk::visit(syntax::Stmt const& /*statement*/, syntax::For const& node, Level /*level*/)
{
    bind(*node.pattern, elementsOf(*node.source));
    visitConditions(node.clauses);
    std::ignore = walk(*node.body);
    if (auto const round = _ownership.loops.find(node.pattern->id); round != _ownership.loops.end())
        finishValues(*node.pattern, round->second);
}

void EffectWalk::visit(syntax::Stmt const& /*statement*/, syntax::Yield const& node, Level /*level*/)
{
    auto const isElement = node.kind == syntax::YieldKind::Element;
    auto const value = isElement ? walk(*node.value).shape : elementsOf(*node.value);
    if (!_sequences.empty())
        _shapes.flow(value, _sequences.back(), node.value->range);
}

void EffectWalk::visit(syntax::Stmt const& /*statement*/, syntax::PropertyDecl const& node, Level level)
{
    auto const let = syntax::Let { .visibility = node.visibility,
                                   .kind = syntax::LetKind::Plain,
                                   .recursion = syntax::Recursion::None,
                                   .bindings = {} };
    for (auto const& accessor: node.accessors)
    {
        auto head = headOf(accessor.function, let, level);
        visitFunction(accessor.function, head);
        _shapes.openResult(head.result, head.pattern, static_cast<uint32_t>(head.parameters.size()));
        _graph.solve();
        // Each use of the property is a call.
        auto const& pattern = *accessor.function.target;
        auto const* const target = targetOf(pattern.id);
        auto const* const topLevel = target == nullptr ? nullptr : std::get_if<TopLevelRef>(target);
        if (auto const type = typeOf(pattern.id); topLevel != nullptr && type)
            _topLevel[std::to_underlying(topLevel->binding)] =
                knownName(pattern, head.shape, *type, DefinitionKind::Function);
    }
}

// }}}
// {{{ Patterns

void EffectWalk::define(syntax::Pattern const& pattern, SharedName name)
{
    auto const* const target = targetOf(pattern.id);
    if (target == nullptr)
        return;
    if (auto const* const local = std::get_if<LocalRef>(target))
    {
        name.name = nameIn(pattern);
        name.home = _homes.size() + _bodiesAhead;
        _locals.insert_or_assign(local->local, std::move(name));
    }
    else if (std::holds_alternative<TopLevelRef>(*target))
    {
        _names.emplace_back(&pattern, name.shape);
    }
}

void EffectWalk::bind(syntax::Pattern const& pattern, ShapeId shape, Binding binding)
{
    auto const bindAll = [&](std::vector<syntax::PatternPtr> const& parts, auto const& partOf) {
        for (auto const index: std::views::iota(std::size_t { 0 }, parts.size()))
            bind(*parts[index], partOf(index), binding);
    };
    if (auto const* const name = std::get_if<syntax::NamePattern>(&pattern.node))
    {
        auto const around = _shapes.lookAt(pattern.range);
        auto own = shape = _shapes.checked(shape, typeOf(pattern.id));
        _shapes.lookAt(around);
        if (_alternatives != nullptr)
            own = _alternatives->at(name->name);
        else if (binding == Binding::Copied)
            own = _shapes.fresh(typeOf(pattern.id));
        _shapes.flow(shape, own, pattern.range);
        define(pattern,
               { .shape = own, .variables = variablesOf(pattern.id), .kind = {}, .fixedArguments = {} });
    }
    else if (auto const* const tuple = std::get_if<syntax::TuplePattern>(&pattern.node))
    {
        bindAll(tuple->elements, [&](std::size_t index) { return _shapes.part(shape, index); });
    }
    else if (auto const* const list = std::get_if<syntax::ListPattern>(&pattern.node))
    {
        bindAll(list->elements, [&](std::size_t /*index*/) { return _shapes.part(shape, 0); });
    }
    else if (auto const* const cons = std::get_if<syntax::ConsPattern>(&pattern.node))
    {
        bind(*cons->head, _shapes.part(shape, 0), binding);
        bind(*cons->tail, shape, binding);
    }
    else if (auto const* const record = std::get_if<syntax::RecordPattern>(&pattern.node))
    {
        auto const* const type = typeAt(pattern.id);
        auto const* const named = type == nullptr ? nullptr : std::get_if<typedtree::NamedType>(type);
        for (auto const& field: record->fields)
        {
            auto const shapes =
                named == nullptr ? std::vector<ShapeId> {} : _shapes.field(*named, shape, field.name);
            bind(*field.pattern, shapes.empty() ? _shapes.unknownShape() : shapes.front(), binding);
        }
    }
    else if (auto const* const constructor = std::get_if<syntax::ConstructorPattern>(&pattern.node))
    {
        bindContent(pattern, *constructor, shape);
    }
    else if (auto const* const alternatives = std::get_if<syntax::OrPattern>(&pattern.node))
    {
        bindAlternatives(*alternatives, shape);
    }
    else if (auto const* const as = std::get_if<syntax::AsPattern>(&pattern.node))
    {
        bind(*as->pattern, shape, binding);
        bind(*as->name, shape, binding);
    }
    else
    {
        // The others define nothing.
        static_assert(std::variant_size_v<syntax::Pattern::Node> == 11);
    }
}

void EffectWalk::bindContent(syntax::Pattern const& pattern,
                             syntax::ConstructorPattern const& node,
                             ShapeId shape)
{
    auto const* const target = targetOf(pattern.id);
    auto const* const ref = target == nullptr ? nullptr : std::get_if<CaseRef>(target);
    if (ref == nullptr || !node.argument)
        return;
    if (ref->type.module != BuiltinModule)
    {
        auto const content = _shapes.content(*ref, shape);
        bind(*node.argument, content ? *content : _shapes.unknownShape());
        return;
    }
    // The content of `Error` is the second part of the type, that of all others the first.
    bind(*node.argument, _shapes.part(shape, ref->name == "Error" ? 1 : 0));
}

void EffectWalk::bindAlternatives(syntax::OrPattern const& node, ShapeId shape)
{
    auto names = std::map<std::string_view, ShapeId> {};
    for (auto const& alternative: node.alternatives)
        syntax::forEachName(*alternative, [&](syntax::Pattern const& name) {
            auto const& text = std::get<syntax::NamePattern>(name.node).name;
            if (!names.contains(text))
                names.emplace(text, _shapes.fresh(typeOf(name.id)));
        });
    auto const* const around = _alternatives;
    if (around == nullptr)
        _alternatives = &names;
    for (auto const& alternative: node.alternatives)
        bind(*alternative, shape);
    _alternatives = around;
}

// }}}
// {{{ Definitions

ShapeId EffectWalk::parameterShape(syntax::Parameter const& parameter)
{
    auto const type = typeOf(parameter.pattern->id);
    auto const name = nameIn(*parameter.pattern);
    auto const shape =
        parameter.type
            ? _shapes.written(*parameter.type,
                              type,
                              { .kind = EffectMismatch::Kind::Argument, .allowed = {}, .taker = name },
                              EffectShapes::Unwritten::AnyEffects)
            : _shapes.fresh(type);
    if (!name.empty())
        _shapes.nameParameter(shape, name);
    _bodiesAhead = 1;
    bind(*parameter.pattern, shape);
    _bodiesAhead = 0;
    return shape;
}

void EffectWalk::swapLocals(Head& head)
{
    if (head.locals)
        std::swap(_locals, *head.locals);
}

bool EffectWalk::isExported(syntax::Let const& let, Level level) const
{
    return level == Level::Top && _file.resolved.kind == typedtree::FileKind::Module
           && let.visibility != syntax::Visibility::Private;
}

EffectWalk::Head EffectWalk::headOf(syntax::Binding const& binding, syntax::Let const& let, Level level)
{
    auto head = Head { .pattern = binding.target->id, .name = nameIn(*binding.target) };
    auto const isTopLevel = level == Level::Top;
    if (isTopLevel)
        head.locals.emplace();
    swapLocals(head);
    for (auto const& parameter: binding.parameters)
    {
        if (parameter.kind == syntax::ParameterKind::Variadic)
            head.fixedArguments = static_cast<uint32_t>(head.parameters.size());
        auto const shape = parameterShape(parameter);
        if (isTopLevel)
            _shapes.openParameter(shape, head.pattern, static_cast<uint32_t>(head.parameters.size()));
        else
            _shapes.forEachArrow(shape, ArrowPosition::Taken, [&](EffectNode node, ArrowPosition position) {
                if (position != ArrowPosition::Given)
                    _helperParameters.emplace(node, head.name);
            });
        head.parameters.push_back(shape);
    }
    swapLocals(head);

    auto resultType = typeOf(binding.target->id);
    for ([[maybe_unused]] auto const& parameter: binding.parameters)
    {
        auto const* const function =
            resultType ? std::get_if<typedtree::FunctionType>(&_file.types[*resultType]) : nullptr;
        resultType = function == nullptr ? std::nullopt : std::optional { function->result };
    }
    if (binding.type)
        head.result =
            _shapes.written(*binding.type,
                            resultType,
                            { .kind = EffectMismatch::Kind::Written, .allowed = {}, .taker = head.name });
    else if (let.recursion == syntax::Recursion::Recursive)
        head.result = _shapes.fresh(resultType);
    head.isResultKnown = binding.type != nullptr || let.recursion == syntax::Recursion::Recursive;

    head.body = _graph.addNode();
    head.arrow = head.body;
    auto const exported = isExported(let, level);
    if (binding.clauses.uses || exported)
    {
        // Callers count what is declared; a parameter that takes any function adds the effects of that one.
        auto const count = exported ? EffectCount::Both : EffectCount::Declared;
        head.arrow = _graph.addNode();
        if (binding.clauses.uses)
        {
            _graph.add(head.arrow, effectsIn(*binding.clauses.uses), count);
            if (_unknownNames == UnknownNames::AnyEffect && hasUnknownName(*binding.clauses.uses))
                _graph.add(head.arrow, NotKnownEffects, EffectCount::Real);
        }
        // In a local function, what is not known are parameters of the function around it.
        _shapes.connect({ .from = head.body,
                          .to = head.arrow,
                          .count = isTopLevel ? EffectCount::Real : EffectCount::RealAndUnknown });
        for (auto const parameter: head.parameters)
            _shapes.forEachArrow(
                parameter, ArrowPosition::Taken, [&](EffectNode node, ArrowPosition position) {
                    if (position != ArrowPosition::Given && _shapes.limitOf(node) == nullptr)
                        _shapes.connect(
                            { .from = node, .to = head.arrow, .kind = EffectEdgeKind::Call, .count = count });
                });
    }
    _sharedArrows.emplace(head.arrow, head.pattern);
    _bodies.push_back({ .pattern = head.pattern,
                        .node = head.body,
                        .definition = isTopLevel ? std::optional { head.pattern } : _definition,
                        .owner = _owner });
    return head;
}

ShapeId EffectWalk::functionShape(Head const& head)
{
    auto shape = head.result;
    auto arrow = head.arrow;
    // Fewer arguments do nothing.
    for (auto const parameter: head.parameters | std::views::reverse)
        shape = _shapes.make(ShapeKind::Function, { parameter, shape }, std::exchange(arrow, NoEffects));
    return shape;
}

ShapeId EffectWalk::resultOf(syntax::Expr const& body,
                             std::optional<typedtree::TypeId> type,
                             std::function<Value()> const& visit)
{
    _exits.emplace_back();
    auto const value = visit().shape;
    auto const exit = std::move(_exits.back());
    _exits.pop_back();
    if (exit.values.empty())
        return value;
    // A `?` gives its error to the caller, but not the value.
    auto const result = _shapes.fresh(type);
    _shapes.flow(value, result, body.range);
    for (auto const& [each, range]: exit.values)
        _shapes.flow(_shapes.part(each, 1), _shapes.part(result, 1), range);
    return result;
}

void EffectWalk::visitFunction(syntax::Binding const& binding, Head& head)
{
    auto const around = _definition;
    if (head.locals)
        _definition = head.pattern;
    if (!head.locals)
    {
        _localFunctions.push_back({ .pattern = head.pattern, .parameters = head.parameters });
        _functionsAround.push_back(head.pattern);
    }
    swapLocals(head);
    inBody(head.body, [&] {
        // What `self` is in the type of a parameter. The result is known only if its type is written.
        visitConditions(binding.clauses, [&](syntax::Clause const& clause) -> std::optional<ShapeId> {
            if (clause.kind == syntax::ClauseKind::Ensures)
                return head.isResultKnown ? std::optional { head.result } : std::nullopt;
            for (auto const& [parameter, shape]: std::views::zip(binding.parameters, head.parameters))
                if (clause.self == parameter.pattern->id)
                    return shape;
            return std::nullopt;
        });
        if (syntax::isOfType(binding.purpose))
        {
            visitCondition(*binding.body);
            return head.result;
        }
        finishParameters(binding.parameters);
        auto const value =
            resultOf(*binding.body, typeOf(binding.body->id), [&] { return walk(*binding.body); });
        if (head.isResultKnown)
            _shapes.flow(value, head.result, binding.body->range);
        else
            head.result = value;
        countRecursion(head.pattern, binding.target->range);
        return head.result;
    });
    swapLocals(head);
    if (!head.locals)
        _functionsAround.pop_back();
    _definition = around;
    head.shape = functionShape(head);
}

ShapeId EffectWalk::shareInGroup(syntax::Binding const& binding)
{
    // Whether it is a function does not matter in its group: what each arrow does comes from its definition.
    auto const shape = _shapes.fresh(typeOf(binding.target->id));
    share(binding,
          { .shape = shape,
            .variables = variablesOf(binding.target->id),
            .kind = DefinitionKind::Function,
            .fixedArguments = {} });
    return shape;
}

void EffectWalk::share(syntax::Binding const& binding, SharedName name)
{
    auto const* const target = targetOf(binding.target->id);
    if (auto const* const topLevel = target == nullptr ? nullptr : std::get_if<TopLevelRef>(target))
    {
        name.name = nameIn(*binding.target);
        _group.insert_or_assign(topLevel->binding, std::move(name));
    }
    else
    {
        name.function = binding.target->id;
        define(*binding.target, std::move(name));
    }
}

void EffectWalk::visitValue(syntax::Binding const& binding,
                            syntax::Let const& let,
                            Level level,
                            std::optional<ShapeId> own)
{
    auto const& target = *binding.target;
    auto const isFunction = isLambda(*binding.body);
    auto const around = _definition;
    auto locals = Locals {};
    auto const* const topLevel =
        targetOf(target.id) == nullptr ? nullptr : std::get_if<TopLevelRef>(targetOf(target.id));
    // A `fun` at the top level has locals of its own.
    auto const hasOwnLocals =
        topLevel != nullptr
        && _file.resolved.bindings[std::to_underlying(topLevel->binding)].kind != BindingKind::Value;
    if (isFunction)
        _lambdaName.emplace(target.id, nameIn(target));
    if (isFunction && level == Level::Top)
        _definition = target.id;

    if (hasOwnLocals)
        std::swap(_locals, locals);
    auto const made = newRef(binding, let, level);
    auto const isLocalFunction = isFunction && level == Level::Local;
    if (isLocalFunction)
        _functionsAround.push_back(target.id);
    auto shape = made ? made->first : walk(*binding.body).shape;
    visitConditions(binding.clauses, [&](syntax::Clause const& clause) {
        auto const isAboutValue = clause.kind == syntax::ClauseKind::Ensures && !isFunction;
        return isAboutValue ? std::optional { shape } : std::nullopt;
    });
    if (isLocalFunction)
        _functionsAround.pop_back();
    if (hasOwnLocals)
        std::swap(_locals, locals);
    _lambdaName.reset();
    _definition = around;
    if (binding.type)
    {
        auto const written = _shapes.written(
            *binding.type,
            typeOf(target.id),
            { .kind = EffectMismatch::Kind::Written, .allowed = {}, .taker = nameIn(target) });
        _shapes.flow(shape, written, binding.body->range);
        shape = written;
    }
    if (own)
        _shapes.flow(shape, *own, binding.body->range);

    bind(target, shape, let.kind == syntax::LetKind::Mutable ? Binding::Copied : Binding::Direct);
    auto const* const local =
        targetOf(target.id) == nullptr ? nullptr : std::get_if<LocalRef>(targetOf(target.id));
    if (local != nullptr && isFunction && let.kind != syntax::LetKind::Mutable)
    {
        _locals.at(local->local).kind = DefinitionKind::Function;
        _locals.at(local->local).function = target.id;
    }
    if (made && local != nullptr)
        _locals.at(local->local).cell = made->second;
    if (made && topLevel != nullptr)
        _topLevelCells.emplace(topLevel->binding, made->second);
    if (topLevel != nullptr && let.kind == syntax::LetKind::Mutable)
        defineVariable(topLevel->binding, target);
    if (let.kind == syntax::LetKind::Use && !_ownership.ends.names.contains(target.id))
        finishLater(target);
    finishNames(target);
    if (let.visibility == syntax::Visibility::Exported)
        exportVariable(nameIn(target), target.range);
}

void EffectWalk::define(syntax::Let const& let, Level level)
{
    auto const isRecursive = let.recursion == syntax::Recursion::Recursive;
    auto const isFunction = [](syntax::Binding const& binding) {
        return !binding.parameters.empty();
    };
    auto heads = std::vector<std::pair<syntax::Binding const*, Head>> {};
    for (auto const& binding: let.bindings)
        if (isFunction(binding))
            heads.emplace_back(&binding, headOf(binding, let, level));
    auto const shareFunction = [&](syntax::Binding const& binding, Head const& head, ShapeId shape) {
        share(binding,
              { .shape = shape,
                .variables = variablesOf(binding.target->id),
                .kind = DefinitionKind::Function,
                .fixedArguments = head.fixedArguments });
    };
    // All of a group are there before the first body, in whatever order they stand.
    auto shared = std::unordered_map<syntax::NodeId, ShapeId> {};
    if (isRecursive)
    {
        for (auto const& binding: let.bindings)
            _recursive.emplace(binding.target->id, nameIn(*binding.target));
        for (auto const& [binding, head]: heads)
            shareFunction(*binding, head, functionShape(head));
        for (auto const& binding: let.bindings)
            if (!isFunction(binding))
                shared.emplace(binding.target->id, shareInGroup(binding));
    }

    auto const enter = [&](syntax::Binding const& binding) {
        if (level == Level::Top)
            _owner = ownerOf(binding);
    };
    for (auto& [binding, head]: heads)
    {
        enter(*binding);
        visitFunction(*binding, head);
    }
    for (auto const& binding: let.bindings)
        if (!isFunction(binding))
        {
            enter(binding);
            auto const own = shared.find(binding.target->id);
            visitValue(
                binding, let, level, own == shared.end() ? std::nullopt : std::optional { own->second });
        }
    if (level == Level::Local)
    {
        if (!isRecursive)
            for (auto const& [binding, head]: heads)
                shareFunction(*binding, head, head.shape);
        return;
    }

    _owner.reset();
    _group.clear();
    for (auto const& [pattern, shape]: _names)
        _shapes.openResult(shape, pattern->id, 0);
    for (auto const& [binding, head]: heads)
    {
        _shapes.openResult(head.result, head.pattern, static_cast<uint32_t>(head.parameters.size()));
        _names.emplace_back(binding->target.get(), head.shape);
    }
    finish(_names);
    _names.clear();
}

std::optional<syntax::NodeId> EffectWalk::ownerOf(syntax::Binding const& binding) const
{
    auto const isOwner = !binding.parameters.empty() || !variablesOf(binding.target->id).empty();
    return isOwner ? std::optional { binding.target->id } : std::nullopt;
}

std::vector<uint32_t> EffectWalk::limitedOf(syntax::Pattern const& pattern,
                                            LimitedVariables const& limited) const
{
    auto const variables = variablesOf(pattern.id);
    auto const isLimited = [&](uint32_t index) {
        // The names in a pattern share the numbers of the top-level code.
        return limited.found.contains({ pattern.id, variables[index] })
               || limited.found.contains({ std::nullopt, variables[index] });
    };
    return std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(variables.size()))
           | std::views::filter(isLimited) | std::ranges::to<std::vector>();
}

EffectWalk::KnownName EffectWalk::knownName(syntax::Pattern const& pattern,
                                            ShapeId shape,
                                            typedtree::TypeId type,
                                            DefinitionKind kind)
{
    auto const binding = std::get<TopLevelRef>(*targetOf(pattern.id)).binding;
    return { .type = _shapes.typeOf(shape, type, pattern.id),
             .variables = variablesOf(pattern.id),
             .kind = kind,
             .fixedArguments = _file.resolved.bindings[std::to_underlying(binding)].fixedArguments,
             .definition = pattern.id,
             .shown = limitedOf(pattern, _shown),
             .kept = limitedOf(pattern, _kept) };
}

void EffectWalk::finish(std::span<std::pair<syntax::Pattern const*, ShapeId> const> names)
{
    shareUsedIn(names);
    _graph.solve();
    for (auto const& [pattern, shape]: names)
    {
        auto const binding = std::get<TopLevelRef>(*targetOf(pattern->id)).binding;
        auto const type = typeOf(pattern->id);
        if (!type)
            continue; // Each use of it finds nothing, and so is not known.
        auto const around = _shapes.lookAt(pattern->range);
        auto const& resolved = _file.resolved.bindings[std::to_underlying(binding)];
        _topLevel[std::to_underlying(binding)] = knownName(
            *pattern,
            shape,
            *type,
            resolved.kind == BindingKind::Function ? DefinitionKind::Function : DefinitionKind::Value);
        auto const exported = _file.exports.find(resolved.name);
        auto const isPrivate = exported == _file.exports.end();
        auto scheme = _shapes.schemeOf(shape,
                                       isPrivate ? _file.types : exported->second.types,
                                       isPrivate ? *type : exported->second.type,
                                       pattern->id);
        scheme.shown = limitedOf(*pattern, _shown);
        scheme.kept = limitedOf(*pattern, _kept);
        _result.definitions.insert_or_assign(pattern->id, std::move(scheme));
        _shapes.lookAt(around);
    }
}

// }}}
// {{{ Results

void EffectWalk::openUncalled()
{
    auto called = std::set<syntax::NodeId> {};
    for (auto open = std::vector<std::optional<syntax::NodeId>> { std::nullopt }; !open.empty();)
    {
        auto const user = open.back();
        open.pop_back();
        for (auto const function: _usedBy[user])
            if (called.insert(function).second)
                open.emplace_back(function);
    }
    for (auto const& [pattern, parameters]: _localFunctions)
        if (!called.contains(pattern))
            for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(parameters.size())))
                _shapes.openParameter(parameters[index], pattern, index);
    _graph.solve();
}

EffectCause EffectWalk::causeOf(EffectEdgeId edge, Effect effect) const
{
    // The way back to where the effect comes from. What is found last is closest to it.
    auto cause = EffectCause { .effect = effect };
    auto next = std::optional { edge };
    while (next)
    {
        auto const& each = _graph.edge(*next);
        if (auto const& place = _shapes.placeOf(each); place.kind)
        {
            cause.kind = *place.kind;
            cause.name = place.name;
            cause.range = place.range;
        }
        if (auto const shared = _sharedArrows.find(each.from); shared != _sharedArrows.end())
        {
            cause.through = shared->second;
            return cause;
        }
        next = _graph.firstEdge(each.from, effect);
        if (!next)
            cause.through = _shapes.usedDefinition(each.from);
    }
    if (effect == Effect::Diverge && cause.kind == CauseKind::Call && !cause.through
        && takesSequence(cause.name))
        cause.kind = CauseKind::Sequence;
    return cause;
}

bool EffectWalk::takesSequence(std::string const& name) const
{
    auto const* const function = _catalogue.findFunction(name);
    if (function == nullptr)
        return false;
    auto const& type = function->type;
    auto next = type.type;
    while (auto const* const arrow = std::get_if<typedtree::FunctionType>(&type.types[next]))
    {
        if (std::holds_alternative<typedtree::SeqType>(type.types[arrow->parameter]))
            return true;
        next = arrow->result;
    }
    return false;
}

bool EffectWalk::comesFrom(EffectNode body, EffectEdgeId edge, Effect effect) const
{
    // The first edges are those of shortest ways, so they never go in a circle.
    auto next = std::optional { edge };
    while (next)
    {
        auto const from = _graph.edge(*next).from;
        if (from == body)
            return true;
        next = _graph.firstEdge(from, effect);
    }
    return false;
}

std::optional<EffectCause> EffectWalk::ownRepetition(EffectNode body,
                                                     std::span<EffectEdgeId const> edges) const
{
    for (auto const edge: edges)
    {
        if (_graph.edge(edge).kind == EffectEdgeKind::Hold)
            continue;
        auto const from = _graph.edge(edge).from;
        if (_sharedArrows.contains(from) || !_graph.value(from).all().contains(Effect::Diverge)
            || comesFrom(body, edge, Effect::Diverge))
            continue;
        auto cause = causeOf(edge, Effect::Diverge);
        if (!cause.through && (cause.kind == CauseKind::Loop || cause.kind == CauseKind::Recursion))
            return cause;
    }
    return std::nullopt;
}

BodyEffects EffectWalk::effectsOf(Body const& body, std::span<EffectEdgeId const> edges) const
{
    auto const& value = _graph.value(body.node);
    auto result = BodyEffects {
        .effects = { .own = value.declared,
                     .ofParameters = body.definition == body.pattern
                                         ? _shapes.parametersIn(body.node, body.pattern)
                                         : std::vector<uint32_t> {} },
        .complete = value.real,
        .causes = {},
        .hasOthers = !value.unknowns.empty(),
    };
    auto const variables = variablesOf(body.pattern);
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(variables.size())))
    {
        if (_shown.found.contains({ body.owner, variables[index] }))
            result.shown.push_back(index);
        if (_kept.found.contains({ body.owner, variables[index] }))
            result.kept.push_back(index);
    }
    auto sorted = std::vector<EffectEdgeId> { edges.begin(), edges.end() };
    // A reader sees a call, but not what the end of a block does. What is done says more than what is kept.
    auto const placeOf = [&](EffectEdgeId edge) {
        auto const& place = _shapes.placeOf(_graph.edge(edge));
        auto const isKept = _graph.edge(edge).kind == EffectEdgeKind::Hold;
        return std::tuple { isKept, place.kind == CauseKind::Finishes, place.range };
    };
    std::ranges::stable_sort(sorted, {}, placeOf);
    auto known = EffectSet {};
    if (auto repetition = ownRepetition(body.node, sorted))
    {
        result.causes.push_back(*std::move(repetition));
        known = { Effect::Diverge };
    }
    for (auto const edge: sorted)
    {
        auto const added = _graph.allOver(_graph.edge(edge)) - known;
        if (added.empty())
            continue;
        for (auto const& info: typedtree::EffectInfos)
        {
            // A function that calls itself has no effect because of that.
            if (!added.contains(info.effect) || comesFrom(body.node, edge, info.effect))
                continue;
            result.causes.push_back(causeOf(edge, info.effect));
            known = known | EffectSet { info.effect };
        }
    }
    std::ranges::stable_sort(result.causes, {}, &EffectCause::range);
    return result;
}

std::string EffectWalk::helperBehind(EffectEdgeId edge, Effect effect, SourceRange const& inside) const
{
    // The effect comes in by a parameter of a local function, where another use of it has given it.
    auto next = std::optional { edge };
    while (next)
    {
        auto const& each = _graph.edge(*next);
        auto const helper = _helperParameters.find(each.to);
        if (helper != _helperParameters.end() && !isWithin(_shapes.placeOf(each).range, inside))
            return helper->second;
        next = _graph.firstEdge(each.from, effect);
    }
    return {};
}

std::vector<EffectMismatch> EffectWalk::mismatches() const
{
    auto found = std::vector<EffectMismatch> {};
    auto order = std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(_graph.edges().size()))
                 | std::ranges::to<std::vector>();
    auto const isDone = [&](uint32_t index) {
        return _graph.edges()[index].kind != EffectEdgeKind::Hold;
    };
    // Where something is wrong with what a body does, what it keeps is no mistake of its own.
    std::ranges::stable_partition(order, isDone);
    auto wrong = std::unordered_set<EffectNode> {};
    for (auto const index: order)
    {
        auto const& edge = _graph.edges()[index];
        auto const isKept = edge.kind == EffectEdgeKind::Hold;
        if (isKept && wrong.contains(edge.to))
            continue;
        auto const* const limit = _graph.isFixed(edge.to) ? _shapes.limitOf(edge.to) : nullptr;
        if (limit == nullptr || limit->hasUnknownName || edge.kind == EffectEdgeKind::Grant)
            continue;
        auto const& given = _graph.value(edge.from);
        // With what the use of a definition has added.
        auto const& taken = _graph.value(edge.to);
        auto const allowed = typedtree::withImplied(taken.declared);
        auto const declared = _graph.declaredOver(edge);
        auto tooMuch = declared - allowed;
        auto const ref = _refsInBodies.find(EffectEdgeId { index });
        auto const holdsOne = edge.from == _refHeld && !tooMuch.empty();
        // Which ref it is says more than the effect.
        if (ref != _refsInBodies.end() || holdsOne)
            tooMuch = tooMuch - EffectSet { Effect::State };
        // Where everything is allowed, nothing has to be known.
        auto const isUnknownWrong = !std::ranges::includes(taken.unknowns, given.unknowns)
                                    && !typedtree::withImplied(NotKnownEffects).isSubsetOf(allowed);
        if (tooMuch.empty() && !isUnknownWrong && ref == _refsInBodies.end() && !holdsOne)
            continue;
        wrong.insert(edge.to);
        auto const& place = _shapes.placeOf(edge);
        auto const& range = place.range;
        auto mismatch = EffectMismatch { .kind = limit->kind,
                                         .range = range,
                                         .given = {},
                                         .allowed = taken.declared,
                                         .taker = limit->taker,
                                         .what = {},
                                         .helper = {},
                                         .written = limit->written };
        if (tooMuch.empty() && ref != _refsInBodies.end())
        {
            mismatch.reason = EffectMismatch::Reason::Ref;
            mismatch.what = ref->second;
        }
        else if (holdsOne)
        {
            mismatch.reason =
                place.kind == CauseKind::Ref ? EffectMismatch::Reason::Ref : EffectMismatch::Reason::Holder;
            mismatch.what = place.name;
        }
        else if (tooMuch.empty())
        {
            mismatch.reason = isKept ? EffectMismatch::Reason::Kept : EffectMismatch::Reason::Parameter;
            // `_` stands for a parameter without a name.
            auto const unknown = std::ranges::find_if_not(given.unknowns, [&](EffectUnknown each) {
                return std::ranges::binary_search(taken.unknowns, each);
            });
            auto const& name = _shapes[*unknown].name;
            mismatch.what = name.empty() ? "_" : name;
        }
        else
        {
            mismatch.given = declared;
            for (auto const& info: typedtree::EffectInfos)
                if (mismatch.helper.empty() && tooMuch.contains(info.effect))
                    mismatch.helper =
                        helperBehind(EffectEdgeId { index }, info.effect, limit->body.value_or(range));
        }
        found.push_back(std::move(mismatch));
    }
    found.append_range(_textMismatches);
    // A function that makes a text of what it keeps is one mistake.
    std::erase_if(found, [&](EffectMismatch const& each) {
        return each.kind == EffectMismatch::Kind::Kept && each.reason != EffectMismatch::Reason::Effects
               && std::ranges::any_of(_textMismatches, [&](EffectMismatch const& other) {
                      return other.kind == EffectMismatch::Kind::Text && other.range == each.range
                             && other.taker == each.taker;
                  });
    });
    if (auto const& place = _shapes.tooLargePlace())
        found.push_back({ .kind = EffectMismatch::Kind::TooLarge,
                          .range = *place,
                          .given = {},
                          .allowed = {},
                          .taker = {},
                          .what = {},
                          .helper = {},
                          .written = {} });
    auto const keyOf = [](EffectMismatch const& each) {
        return std::tie(each.range, each.kind, each.taker, each.what);
    };
    std::ranges::stable_sort(found, {}, keyOf);
    // A function with several arrows is one mistake.
    auto merged = std::vector<EffectMismatch> {};
    for (auto& each: found)
    {
        if (merged.empty() || keyOf(merged.back()) != keyOf(each))
            merged.push_back(std::move(each));
        else
            merged.back().given = merged.back().given | each.given;
    }
    return merged;
}

// }}}

} // namespace endo::frontend
