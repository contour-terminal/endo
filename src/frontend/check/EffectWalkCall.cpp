// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <charconv>
#include <ranges>
#include <span>
#include <tuple>
#include <variant>

#include <frontend/check/BuiltinSchemes.hpp>
#include <frontend/check/CallArguments.hpp>
#include <frontend/check/EffectWalk.hpp>
#include <frontend/check/LockLevels.hpp>
#include <frontend/check/ThreadFunctions.hpp>

/// Expressions: which function goes where, and what is called.
namespace endo::frontend
{

namespace
{
    using typedtree::EffectSet;

    template <typename... Visitors>
    struct Overloaded: Visitors...
    {
        using Visitors::operator()...;
    };

    [[nodiscard]] std::vector<ArrowEffects> arrowsFrom(EffectScheme const& scheme)
    {
        return scheme.arrows | std::views::transform([](LatentEffects const& each) {
                   return ArrowEffects { .declared = each.own,
                                         .real = each.own,
                                         .ofParameters = each.ofParameters,
                                         .written = {},
                                         .hasUnknownName = each.hasUnknownName };
               })
               | std::ranges::to<std::vector>();
    }
} // namespace

EffectWalk::Value EffectWalk::walk(syntax::Expr const& expr)
{
    // Only the function that is the value of a definition has its name.
    auto const isWrapper = std::holds_alternative<syntax::Paren>(expr.node)
                           || std::holds_alternative<syntax::Lambda>(expr.node)
                           || std::holds_alternative<syntax::PlaceholderLambda>(expr.node);
    if (!isWrapper)
        _lambdaName.reset();
    auto const around = _shapes.lookAt(expr.range);
    auto value = std::visit([&](auto const& node) { return visit(expr, node); }, expr.node);
    // Whatever way does not give a value its functions, they are not lost.
    value.shape = _shapes.checked(value.shape, typeOf(expr.id));
    _shapes.lookAt(around);
    return value;
}

void EffectWalk::walkIfAny(syntax::ExprPtr const& expr)
{
    if (expr)
        std::ignore = walk(*expr);
}

ShapeId EffectWalk::elementsOf(syntax::Expr const& source)
{
    auto const shape = walk(source).shape;
    if (auto const* const type = typeAt(source.id);
        type != nullptr && std::holds_alternative<typedtree::SeqType>(*type))
        countEffects({ typedtree::Effect::Diverge }, CauseKind::Sequence, {}, source.range);
    return _shapes.part(shape, 0);
}

// {{{ Names

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::Unreachable const& /*node*/)
{
    return { .shape = _shapes.fresh(typeOf(expr.id)) };
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::Name const& /*node*/)
{
    auto const* const target = targetOf(expr.id);
    return target == nullptr ? unknownValue() : use(expr.id, *target, expr.range);
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::ValueFulfils const& node)
{
    walkIfAny(node.value);
    for (auto const& value: node.values)
        walkIfAny(value);
    return {};
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::BuiltinName const& /*node*/)
{
    auto const* const target = targetOf(expr.id);
    return target == nullptr ? unknownValue() : use(expr.id, *target, expr.range);
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::Placeholder const& /*node*/)
{
    return { .shape = _placeholders.empty() ? _shapes.unknownShape() : _placeholders.back() };
}

EffectWalk::Value EffectWalk::use(syntax::NodeId node, Target const& target, SourceRange range)
{
    mention(node, target);
    auto const value =
        std::visit(Overloaded {
                       [&](LocalRef const& ref) {
                           auto const known = _locals.find(ref.local);
                           if (known != _locals.end() && known->second.function)
                               _usedBy[_functionsAround.empty() ? std::nullopt
                                                                : std::optional { _functionsAround.back() }]
                                   .insert(*known->second.function);
                           return known == _locals.end() ? unknownValue()
                                                         : useShared(node, known->second, _owner, range);
                       },
                       [&](TopLevelRef const& ref) {
                           auto const index = std::to_underlying(ref.binding);
                           auto const& binding = _file.resolved.bindings[index];
                           if (binding.kind == BindingKind::Getter || binding.kind == BindingKind::Setter)
                               return readOwnProperty(node, ref.binding, range);
                           if (auto const shared = _group.find(ref.binding); shared != _group.end())
                               return useShared(node, shared->second, binding.node, range);
                           if (isVariable(target))
                               useVariable(binding.name, range, ref.binding);
                           return _topLevel[index] ? useKnown(node, *_topLevel[index], binding.name, range)
                                                   : unknownValue();
                       },
                       [&](ImportRef const& ref) { return useImport(node, ref, range); },
                       [&](BuiltinRef const& ref) { return useBuiltin(node, ref.name, range); },
                       [&](TypeRef const& ref) { return useConversion(node, ref, ShapeKind::Plain); },
                       [&](CaseRef const& ref) { return useCase(node, ref); },
                       [&](TryRef const& ref) { return useConversion(node, ref.type, ShapeKind::Option); },
                       // It belongs to a condition.
                       [&](ConditionRef const& /*ref*/) {
                           return _clauseValue ? Value { .shape = *_clauseValue } : unknownValue();
                       },
                   },
                   target);
    hold(node, target, value, range);
    return value;
}

EffectWalk::Value EffectWalk::useShared(syntax::NodeId node,
                                        SharedName const& name,
                                        std::optional<syntax::NodeId> owner,
                                        SourceRange range)
{
    auto const passing = name.kind == DefinitionKind::Function ? Passing::Next : Passing::All;
    auto const arguments = _file.typeArguments.find(node);
    if (name.variables.empty() || arguments == _file.typeArguments.end())
        return { .shape = name.shape, .passing = passing };
    auto replacements = std::unordered_map<uint32_t, ShapeId> {};
    for (auto const& [number, argument]: std::views::zip(name.variables, arguments->second))
    {
        auto const shape = _shapes.fresh(argument);
        replacements.emplace(number, shape);
        giveFor(_shown, { owner, number }, givenType(node, argument, name.name, range));
        giveFor(_kept, { owner, number }, givenToKeep(node, argument, shape, name.name, range));
    }
    return { .shape = _shapes.substitute(name.shape, replacements), .passing = passing };
}

EffectWalk::Value EffectWalk::useKnown(syntax::NodeId node,
                                       KnownName const& name,
                                       std::string const& text,
                                       SourceRange range)
{
    auto variables = std::vector<ShapeId> {};
    if (auto const arguments = _file.typeArguments.find(node); arguments != _file.typeArguments.end())
        for (auto const& [number, argument]: std::views::zip(name.variables, arguments->second))
        {
            if (number >= variables.size())
                variables.resize(number + 1, PlainShape);
            variables[number] = _shapes.fresh(argument);
        }
    if (auto const arguments = _file.typeArguments.find(node); arguments != _file.typeArguments.end())
    {
        for (auto const index: name.shown)
        {
            auto const given = givenType(node, arguments->second.at(index), text, range);
            limit(_shown, given.variables);
            check(given);
        }
        for (auto const index: name.kept)
        {
            auto const shape = variables.at(name.variables.at(index));
            auto const given = givenToKeep(node, arguments->second.at(index), shape, text, range);
            limit(_kept, given.variables);
            check(given);
        }
    }
    return { .shape = _shapes.instance(name.type, variables, text, name.definition),
             .passing = name.kind == DefinitionKind::Function ? Passing::Next : Passing::All };
}

EffectWalk::Value EffectWalk::useBuiltin(syntax::NodeId node, std::string const& name, SourceRange range)
{
    if (_catalogue.findProperty(name) != nullptr)
        return readShellProperty(node, name, range);
    if (auto const effects = effectsOfLanguageName(name))
        return useLanguageFunction(node, *effects);
    if (changesWithCommands(name))
        countEffects({ typedtree::Effect::State }, CauseKind::Variable, name, range);
    auto known = _builtins.find(name);
    if (known == _builtins.end())
    {
        auto const* const function = _catalogue.findFunction(name);
        if (function == nullptr)
            return unknownValue();
        auto const count = static_cast<uint32_t>(function->type.variables.size());
        known = _builtins
                    .emplace(name,
                             KnownName { .type = { .types = &function->type.types,
                                                   .type = function->type.type,
                                                   .arrows = arrowsFrom(function->effects) },
                                         .variables = std::views::iota(uint32_t { 0 }, count)
                                                      | std::ranges::to<std::vector>(),
                                         .kind = function->arity > 0 ? DefinitionKind::Function
                                                                     : DefinitionKind::Value,
                                         .fixedArguments = {},
                                         .definition = {},
                                         .shown = {},
                                         .kept = {} })
                    .first;
    }
    auto const value = useKnown(node, known->second, name, range);
    if (auto const* const function = _catalogue.findFunction(name);
        function != nullptr && function->runsOn == syntax::RunsOn::OtherThreads)
        keepStateFrom(value.shape, name, range);
    if (takesLock(name))
        return useLock(node, value, name, range);
    auto const arguments = _file.typeArguments.find(node);
    if (!makesText(name) || arguments == _file.typeArguments.end())
        return value;
    std::ranges::for_each(arguments->second, [&](auto argument) { limit(_shown, shownIn(argument)); });
    if (std::ranges::none_of(arguments->second, [&](auto argument) { return holdsRef(argument); }))
        return value;
    // The value is the only parameter of these functions.
    auto const arrow = _graph.addNode();
    _graph.add(arrow, { typedtree::Effect::State });
    _shapes.connect({ .from = _shapes[value.shape].arrow, .to = arrow });
    auto parts = _shapes[value.shape].parts;
    return { .shape = _shapes.make(ShapeKind::Function, std::move(parts), arrow), .passing = value.passing };
}

EffectWalk::Value EffectWalk::useLock(syntax::NodeId node,
                                      Value const& value,
                                      std::string const& name,
                                      SourceRange range)
{
    using typedtree::Effect;
    using typedtree::EffectSet;
    auto const known = _lockLevels.find(node);
    auto const level = known == _lockLevels.end() ? std::nullopt : std::optional { known->second };
    // Its parameters are the lock and the function. If the level is not known, a check compares it when it
    // runs.
    auto const taker = _shapes.part(value.shape, 1);
    auto const inner = _graph.addNode();
    _graph.add(inner, EffectSet::locksFrom(level.value_or(0)));
    _shapes.connect({ .from = _shapes[taker].arrow, .to = inner });
    // Whoever holds a lock must give it back, and wait only for locks with a higher level.
    auto const free = level == EffectSet::HighestLevel ? EffectSet { Effect::Shared }
                                                       : EffectSet::locksFrom(level ? *level + 1 : 0);
    auto const limited = _shapes.limited({ .kind = EffectMismatch::Kind::Lock,
                                           .allowed = free
                                                      | EffectSet { Effect::Console,
                                                                    Effect::FsRead,
                                                                    Effect::FsWrite,
                                                                    Effect::Net,
                                                                    Effect::Env,
                                                                    Effect::Clock,
                                                                    Effect::Random,
                                                                    Effect::State,
                                                                    Effect::Gc },
                                           .taker = name });
    auto const function = _shapes.part(taker, 0);
    _shapes.connect({ .from = _shapes[function].arrow,
                      .to = limited,
                      .place = _shapes.addPlace({ .range = range, .kind = std::nullopt, .name = {} }) });
    auto const rest = _shapes.make(ShapeKind::Function, { function, _shapes.part(taker, 1) }, inner);
    return { .shape = _shapes.make(
                 ShapeKind::Function, { _shapes.part(value.shape, 0), rest }, _shapes[value.shape].arrow),
             .passing = value.passing };
}

void EffectWalk::keepStateFrom(ShapeId taker, std::string const& name, SourceRange range)
{
    auto const limited = _shapes.limited({ .kind = EffectMismatch::Kind::Thread,
                                           .allowed = typedtree::EffectSet { typedtree::Effect::Process,
                                                                             typedtree::Effect::Gc,
                                                                             typedtree::Effect::Threads }
                                                      | typedtree::EffectSet::locksFrom(0),
                                           .taker = name });
    auto const place = _shapes.addPlace({ .range = range, .kind = std::nullopt, .name = {} });
    auto const& info = *findThreadFunction(name);
    for (auto index = std::size_t { 0 }; _shapes[taker].kind == ShapeKind::Function; ++index)
    {
        auto const parameter = _shapes.part(taker, 0);
        if (info.runsArgument(index))
            _shapes.connect({ .from = _shapes[parameter].arrow, .to = limited, .place = place });
        taker = _shapes.part(taker, 1);
    }
}

ModuleValue const* EffectWalk::valueOf(ImportRef const& import) const
{
    auto const module = _modules.find(import.module);
    if (module == _modules.end())
        return nullptr;
    auto const value = module->second->values.find(import.name);
    return value == module->second->values.end() ? nullptr : &value->second;
}

bool EffectWalk::isProperty(ImportRef const& import) const
{
    auto const* const value = valueOf(import);
    return value != nullptr && value->kind != ValueKind::Value;
}

EffectWalk::KnownName const* EffectWalk::importedName(ImportRef const& import)
{
    auto const [entry, isNew] = _imports.try_emplace(import);
    if (!isNew)
        return entry->second ? &*entry->second : nullptr;
    auto const* const value = valueOf(import);
    if (value == nullptr || !value->type)
        return nullptr;
    auto const& type = *value->type;
    auto const count = static_cast<uint32_t>(type.variables.size());
    // Of what is not known, all variables count.
    auto const limited = [&](std::optional<std::vector<uint32_t>> EffectScheme::* variables) {
        auto known = value->effects ? value->effects->type.*variables : std::nullopt;
        return known ? *std::move(known)
                     : std::views::iota(uint32_t { 0 }, count) | std::ranges::to<std::vector>();
    };
    entry->second = KnownName {
        .type = { .types = &type.types,
                  .type = type.type,
                  .arrows =
                      value->effects ? arrowsFrom(value->effects->type) : std::vector<ArrowEffects> {} },
        .variables = std::views::iota(uint32_t { 0 }, count) | std::ranges::to<std::vector>(),
        .kind = value->arity > 0 ? DefinitionKind::Function : DefinitionKind::Value,
        .fixedArguments = value->fixedArguments,
        .definition = {},
        .shown = limited(&EffectScheme::shown),
        .kept = limited(&EffectScheme::kept),
    };
    return &*entry->second;
}

void EffectWalk::countUndeclared(ImportRef const& import, SourceRange range)
{
    auto const* const value = valueOf(import);
    if (value == nullptr || !value->effects || !isSession(import.module))
        return;
    auto const further = mayBe(value->furtherEffects) ? NotKnownEffects : EffectSet {};
    countEffects(value->undeclared | further,
                 CauseKind::Call,
                 std::string { writtenName(import.name) },
                 range,
                 EffectCount::Real);
}

EffectWalk::Value EffectWalk::useImport(syntax::NodeId node, ImportRef const& import, SourceRange range)
{
    countUndeclared(import, range);
    if (isProperty(import))
        return readImportedProperty(node, import, range);
    auto const name = std::string { writtenName(import.name) };
    auto const* const value = valueOf(import);
    auto const isKnown = value != nullptr && value->effects && value->effects->get;
    countEffects(isKnown ? value->effects->get->own : _shapes.notKnown(), CauseKind::Variable, name, range);
    auto const* const known = importedName(import);
    if (known == nullptr)
        return unknownValue();
    return useKnown(node, *known, name, range);
}

/// `ref`, `force` and `args`.
EffectWalk::Value EffectWalk::useLanguageFunction(syntax::NodeId node, EffectSet effects)
{
    auto const* const type = typeAt(node);
    auto const* const function = type == nullptr ? nullptr : std::get_if<typedtree::FunctionType>(type);
    if (function == nullptr)
        return {};
    auto const arrow = _graph.addNode();
    _graph.add(arrow, effects);
    // `lazy<'a> -> 'a`, and `'a -> ref<'a>`.
    auto const isForce = std::holds_alternative<typedtree::LazyType>(_file.types[function->parameter]);
    auto const content = _shapes.fresh(isForce ? function->result : function->parameter);
    auto const whole = _shapes.make(isForce ? ShapeKind::Lazy : ShapeKind::Ref, { content });
    return { .shape = _shapes.make(
                 ShapeKind::Function, { isForce ? whole : content, isForce ? content : whole }, arrow),
             .passing = Passing::Next };
}

EffectWalk::Value EffectWalk::useCase(syntax::NodeId node, CaseRef const& target)
{
    auto const* const type = typeAt(node);
    if (type == nullptr)
        return unknownValue();
    auto const* const function = std::get_if<typedtree::FunctionType>(type);
    if (function == nullptr)
        return { .shape = _shapes.fresh(typeOf(node)) };
    auto content = PlainShape;
    auto whole = PlainShape;
    if (target.type.module == BuiltinModule)
    {
        // The content of `Error` is the second part of the type, that of all others the first.
        content = _shapes.fresh(function->parameter);
        auto const parts = typedtree::partsOf(_file.types[function->result]);
        if (parts.size() == 1)
            whole = _shapes.make(ShapeKind::Option, { content });
        else if (target.name == "Error")
            whole = _shapes.make(ShapeKind::Result, { _shapes.fresh(parts.front()), content });
        else
            whole = _shapes.make(ShapeKind::Result, { content, _shapes.fresh(parts.back()) });
    }
    else
    {
        whole = _shapes.fresh(function->result);
        auto const known = _shapes.content(target, whole);
        content = known ? *known : _shapes.unknownShape();
        if (_collected.contains({ .module = target.type.module, .name = target.type.name }))
        {
            auto const arrow = _graph.addNode();
            _graph.add(arrow, { typedtree::Effect::Gc });
            return { .shape = _shapes.make(ShapeKind::Function, { content, whole }, arrow),
                     .passing = Passing::Next };
        }
    }
    return { .shape = _shapes.make(ShapeKind::Function, { content, whole }), .passing = Passing::Next };
}

EffectWalk::Value EffectWalk::useConversion(syntax::NodeId node, TypeRef const& type, ShapeKind result)
{
    auto const name = TypeName { .module = type.module, .name = type.name };
    auto const* const parts = _shapes.partsOf(name);
    auto const* const conversion =
        parts == nullptr ? nullptr : std::get_if<ConversionParts>(&parts->definition);
    if (type.module == BuiltinModule)
        // It gives a number.
        return { .shape = _shapes.make(ShapeKind::Function, { PlainShape, PlainShape }) };
    if (conversion == nullptr || !conversion->make)
        return unknownValue();
    // `'a -> Name<'a>`: the arguments of the name tell which variable is which.
    auto const& make = *conversion->make;
    auto variables = std::vector<ShapeId> {};
    if (auto const arguments = _file.typeArguments.find(node); arguments != _file.typeArguments.end())
        for (auto const argument: arguments->second)
            variables.push_back(_shapes.fresh(argument));
    auto shapes = std::vector<ShapeId> {};
    auto const& function = std::get<typedtree::FunctionType>(make.types[make.type]);
    if (auto const* const named = std::get_if<typedtree::NamedType>(&make.types[function.result]))
        for (auto const argument: named->arguments)
        {
            auto const* const number = std::get_if<typedtree::TypeVariable>(&make.types[argument]);
            shapes.push_back(number != nullptr && number->index < variables.size() ? variables[number->index]
                                                                                   : _shapes.unknownShape());
        }
    auto const known = _shapes.base(
        name, shapes, { .kind = EffectMismatch::Kind::Argument, .allowed = {}, .taker = type.name });
    auto const base = known ? *known : _shapes.unknownShape();
    auto const whole = result == ShapeKind::Option ? _shapes.make(ShapeKind::Option, { base }) : base;
    return { .shape = _shapes.make(ShapeKind::Function, { base, whole }), .passing = Passing::Next };
}

// }}}
// {{{ Calls

std::string EffectWalk::nameOf(syntax::Expr const& callee)
{
    return std::visit(Overloaded {
                          [](syntax::Name const& node) { return node.name; },
                          [](syntax::BuiltinName const& node) { return node.name; },
                          [](syntax::Paren const& node) { return nameOf(*node.inner); },
                          [](syntax::Call const& node) { return nameOf(*node.callee); },
                          [](syntax::Field const& node) {
                              auto const base = nameOf(*node.base);
                              return base.empty() ? node.name : base + "." + node.name;
                          },
                          [](auto const& /*node*/) { return std::string {}; },
                      },
                      callee.node);
}

EffectWalk::Value EffectWalk::pass(Value function,
                                   std::pair<ShapeId, SourceRange> const& argument,
                                   syntax::Expr const& callee)
{
    auto const kind = _shapes[function.shape].kind;
    if (kind == ShapeKind::Mixed)
    {
        count(_shapes[function.shape].arrow, CauseKind::Call, nameOf(callee), callee.range);
        _shapes.flow(argument.first, function.shape, argument.second);
        return function;
    }
    if (kind != ShapeKind::Function)
    {
        countEffects(_shapes.notKnown(), CauseKind::Call, nameOf(callee), callee.range);
        return unknownValue();
    }
    if (function.passing == Passing::Next)
        count(_shapes[function.shape].arrow, CauseKind::Call, nameOf(callee), callee.range);
    if (function.passing == Passing::All)
    {
        auto rest = function.shape;
        while (_shapes[rest].kind == ShapeKind::Function)
        {
            count(_shapes[rest].arrow, CauseKind::Call, nameOf(callee), callee.range);
            rest = _shapes.part(rest, 1);
        }
        function.passing = Passing::Counted;
    }
    _shapes.flow(argument.first, _shapes.part(function.shape, 0), argument.second);
    return { .shape = _shapes.part(function.shape, 1), .passing = function.passing };
}

std::optional<uint32_t> EffectWalk::fixedArgumentsOf(syntax::Expr const& callee)
{
    auto const* const target = targetOf(callee.id);
    if (target == nullptr)
        return std::nullopt;
    if (auto const* const local = std::get_if<LocalRef>(target))
    {
        auto const known = _locals.find(local->local);
        return known == _locals.end() ? std::nullopt : known->second.fixedArguments;
    }
    if (auto const* const topLevel = std::get_if<TopLevelRef>(target))
        return _file.resolved.bindings[std::to_underlying(topLevel->binding)].fixedArguments;
    auto const* const import = std::get_if<ImportRef>(target);
    auto const* const known = import == nullptr ? nullptr : importedName(*import);
    return known == nullptr ? std::nullopt : known->fixedArguments;
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::Call const& node)
{
    noteRefArgument(expr);
    auto function = walk(*node.callee);
    auto const fixedArguments = fixedArgumentsOf(*node.callee);
    auto const arguments = argumentsOf(node, fixedArguments);
    auto const single = std::min(arguments.size(), std::size_t { fixedArguments.value_or(~uint32_t { 0 }) });
    auto kept = std::vector<Held> {};
    for (auto const& argument: arguments.first(single))
    {
        auto const shape = walk(*argument).shape;
        kept.push_back(heldArgument(*argument, shape));
        function = pass(function, { shape, argument->range }, *node.callee);
    }
    if (!fixedArguments || arguments.size() < *fixedArguments)
        return withKept(function, kept);

    // The other arguments, maybe none, are the elements of the last one.
    auto const element = _shapes.part(_shapes.part(function.shape, 0), 0);
    for (auto const& argument: arguments.subspan(single))
    {
        auto const shape = walk(*argument).shape;
        kept.push_back(heldArgument(*argument, shape));
        _shapes.flow(shape, element, argument->range);
    }
    return withKept(pass(function, { _shapes.part(function.shape, 0), node.callee->range }, *node.callee),
                    kept);
}

EffectWalk::Value EffectWalk::compose(syntax::Binary const& node)
{
    auto const isForward = node.op == syntax::BinaryOp::ComposeForward;
    auto const left = walk(*node.left);
    auto const right = walk(*node.right);
    auto const& [first, firstExpr] = isForward ? std::tie(left, *node.left) : std::tie(right, *node.right);
    auto const& [second, secondExpr] = isForward ? std::tie(right, *node.right) : std::tie(left, *node.left);
    auto const parameter = _shapes.part(first.shape, 0);
    auto const arrow = _graph.addNode();
    auto result = PlainShape;
    within(arrow, [&] {
        auto const between = pass(first, { parameter, firstExpr.range }, firstExpr);
        result = pass(second, { between.shape, firstExpr.range }, secondExpr).shape;
    });
    keep(arrow, heldArgument(firstExpr, first.shape));
    keep(arrow, heldArgument(secondExpr, second.shape));
    return { .shape = _shapes.make(ShapeKind::Function, { parameter, result }, arrow) };
}

EffectWalk::Value EffectWalk::memberFunction(syntax::Expr const& expr, MemberUse const& use, Held const& base)
{
    auto function = this->use(expr.id, use.function, expr.range);
    if (use.receiver == 0)
        return withKept(pass(function, { base.shape, expr.range }, expr), std::span { &base, 1 });
    // `xs.map f` is `map f xs`: the other parameters come first, and the last of them runs the function.
    auto others = std::vector<ShapeId> {};
    auto const arrow = _graph.addNode();
    auto result = function;
    within(arrow, [&] {
        for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, use.receiver))
        {
            others.push_back(_shapes.part(result.shape, 0));
            result = pass(result, { others.back(), expr.range }, expr);
        }
        result = pass(result, { base.shape, expr.range }, expr);
    });
    auto held = base;
    held.values = valuesOf(base.type, _homes.size());
    keep(arrow, held);
    auto shape = result.shape;
    auto last = arrow;
    for (auto const other: others | std::views::reverse)
        shape = _shapes.make(ShapeKind::Function, { other, shape }, std::exchange(last, NoEffects));
    return { .shape = shape, .passing = Passing::Next };
}

// }}}
// {{{ Functions

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::Lambda const& node)
{
    auto const name = std::exchange(_lambdaName, std::nullopt);
    auto parameters = std::vector<ShapeId> {};
    for (auto const& parameter: node.parameters)
        parameters.push_back(parameterShape(parameter));
    auto const body = _graph.addNode();
    auto const written = node.type == nullptr
                             ? std::nullopt
                             : std::optional { _shapes.written(*node.type,
                                                               typeOf(node.body->id),
                                                               { .kind = EffectMismatch::Kind::Written,
                                                                 .allowed = {},
                                                                 .taker = name ? name->second : "" }) };
    auto result = PlainShape;
    inBody(body, [&] {
        visitConditions(node.clauses, [&](syntax::Clause const& clause) -> std::optional<ShapeId> {
            if (clause.kind == syntax::ClauseKind::Ensures)
                return written;
            for (auto const& [parameter, shape]: std::views::zip(node.parameters, parameters))
                if (clause.self == parameter.pattern->id)
                    return shape;
            return std::nullopt;
        });
        finishParameters(node.parameters);
        result = resultOf(*node.body, typeOf(node.body->id), [&] { return walk(*node.body); });
        if (name)
            countRecursion(name->first, expr.range);
        return result;
    });
    if (written)
    {
        _shapes.flow(result, *written, node.body->range);
        result = *written;
    }
    if (name)
    {
        _sharedArrows.emplace(body, name->first);
        _bodies.push_back(
            { .pattern = name->first, .node = body, .definition = _definition, .owner = _owner });
        if (name->first != _definition)
            _localFunctions.push_back({ .pattern = name->first, .parameters = parameters });
    }
    auto shape = result;
    auto arrow = body;
    for (auto const parameter: parameters | std::views::reverse)
        shape = _shapes.make(ShapeKind::Function, { parameter, shape }, std::exchange(arrow, NoEffects));
    std::ignore = expr;
    return { .shape = shape };
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::PlaceholderLambda const& node)
{
    auto const name = std::exchange(_lambdaName, std::nullopt);
    auto const* const type = typeAt(expr.id);
    auto const* const function = type == nullptr ? nullptr : std::get_if<typedtree::FunctionType>(type);
    auto const parameter =
        _shapes.fresh(function == nullptr ? std::nullopt : std::optional { function->parameter });
    auto const body = _graph.addNode();
    auto result = PlainShape;
    _placeholders.push_back(parameter);
    inBody(body, [&] {
        result = resultOf(*node.body, typeOf(node.body->id), [&] { return walk(*node.body); });
        return result;
    });
    _placeholders.pop_back();
    if (name)
    {
        _sharedArrows.emplace(body, name->first);
        _bodies.push_back(
            { .pattern = name->first, .node = body, .definition = _definition, .owner = _owner });
    }
    return { .shape = _shapes.make(ShapeKind::Function, { parameter, result }, body) };
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::Lazy const& node)
{
    auto const body = _shapes.limited({ .kind = EffectMismatch::Kind::Lazy,
                                        .allowed = {},
                                        .taker = {},
                                        .written = {},
                                        .body = expr.range });
    auto value = Value {};
    inBody(body, [&] {
        value = walk(*node.body);
        return value.shape;
    });
    return { .shape = _shapes.make(ShapeKind::Lazy, { value.shape }) };
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::Seq const& node)
{
    auto const* const type = typeAt(expr.id);
    auto const* const sequence = type == nullptr ? nullptr : std::get_if<typedtree::SeqType>(type);
    auto const element =
        _shapes.fresh(sequence == nullptr ? std::nullopt : std::optional { sequence->element });
    auto const body = _shapes.limited({ .kind = EffectMismatch::Kind::Seq,
                                        .allowed = { typedtree::Effect::Diverge },
                                        .taker = {},
                                        .written = {},
                                        .body = expr.range });
    _sequences.push_back(element);
    inBody(body, [&] {
        std::ignore = walk(*node.body);
        return element;
    });
    _sequences.pop_back();
    return { .shape = _shapes.make(ShapeKind::Seq, { element }) };
}

// }}}
// {{{ Values made of others

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::Paren const& node)
{
    return walk(*node.inner);
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::Tuple const& node)
{
    auto parts = std::vector<ShapeId> {};
    for (auto const& element: node.elements)
        parts.push_back(walk(*element).shape);
    return { .shape = _shapes.make(ShapeKind::Tuple, std::move(parts)) };
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::List const& node)
{
    // `[1..5]` has the Range as its only element, whose value is the list.
    if (node.elements.size() == 1 && std::holds_alternative<syntax::Range>(node.elements.front()->node))
        return walk(*node.elements.front());
    auto const list = _shapes.fresh(typeOf(expr.id));
    for (auto const& element: node.elements)
        _shapes.flow(walk(*element).shape, _shapes.part(list, 0), element->range);
    return { .shape = list };
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::Range const& node)
{
    walkIfAny(node.first);
    walkIfAny(node.step);
    walkIfAny(node.last);
    return {};
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::Comprehension const& node)
{
    for (auto const& generator: node.generators)
    {
        bind(*generator.pattern, elementsOf(*generator.source));
        walkIfAny(generator.guard);
    }
    return { .shape = _shapes.make(ShapeKind::List, { walk(*node.body).shape }) };
}

void EffectWalk::walkFields(std::span<syntax::FieldInit const> fields,
                            std::optional<typedtree::TypeId> type,
                            ShapeId whole)
{
    auto const* const named = type ? std::get_if<typedtree::NamedType>(&_file.types[*type]) : nullptr;
    for (auto const& field: fields)
    {
        auto const value = walk(*field.value).shape;
        if (value == PlainShape)
            continue;
        auto shapes = named == nullptr ? std::vector<ShapeId> {} : _shapes.field(*named, whole, field.name);
        if (shapes.empty())
            shapes.push_back(_shapes.unknownShape());
        for (auto const shape: shapes)
            _shapes.flow(value, shape, field.value->range);
    }
}

void EffectWalk::countCollected(syntax::Expr const& record)
{
    auto const* const type = typeAt(record.id);
    auto const* const named = type == nullptr ? nullptr : std::get_if<typedtree::NamedType>(type);
    if (named != nullptr && _collected.contains({ .module = named->module, .name = named->name }))
        countEffects({ typedtree::Effect::Gc }, CauseKind::Collected, named->name, record.range);
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::Record const& node)
{
    countCollected(expr);
    auto const type = typeOf(expr.id);
    auto const record = _shapes.fresh(type);
    walkFields(node.fields, type, record);
    return { .shape = record };
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::Update const& node)
{
    countCollected(expr);
    auto const base = walk(*node.base).shape;
    auto const record = _shapes.fresh(typeOf(expr.id));
    _shapes.flow(base, record, node.base->range);
    walkFields(node.fields, typeOf(expr.id), record);
    return { .shape = record };
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::Interpolation const& node)
{
    for (auto const& part: node.parts)
    {
        std::ignore = walk(*part);
        if (auto const type = typeOf(part->id))
            showText(*type, *part);
    }
    return {};
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::Index const& node)
{
    auto const list = walk(*node.base).shape;
    std::ignore = walk(*node.index);
    return { .shape = _shapes.part(list, 0) };
}

// }}}
// {{{ Fields

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::Field const& node)
{
    if (auto const* const target = targetOf(expr.id))
        return use(expr.id, *target, expr.range);
    auto const type = typeOf(node.base->id);
    if (type && node.access == syntax::FieldAccess::Direct && !_file.members.contains(expr.id)
        && std::holds_alternative<typedtree::RefType>(_file.types[*type]))
        _refInPlace = node.base->id;
    auto const base = walk(*node.base).shape;
    if (node.access == syntax::FieldAccess::Direct)
        return member(expr, node, type, base);

    auto const* const option = type ? std::get_if<typedtree::OptionType>(&_file.types[*type]) : nullptr;
    if (option == nullptr)
        return {};
    auto const value = member(expr, node, option->value, _shapes.part(base, 0)).shape;
    // A field that is an option itself is not wrapped once more.
    auto const isOption = _shapes[value].kind == ShapeKind::Option || _shapes[value].kind == ShapeKind::Mixed;
    return { .shape = isOption ? value : _shapes.make(ShapeKind::Option, { value }) };
}

EffectWalk::Value EffectWalk::member(syntax::Expr const& expr,
                                     syntax::Field const& node,
                                     std::optional<typedtree::TypeId> type,
                                     ShapeId base)
{
    if (auto const function = _file.members.find(expr.id); function != _file.members.end())
        return memberFunction(expr,
                              function->second,
                              { .shape = base,
                                .ref = refIn(type),
                                .type = type,
                                .values = {},
                                .name = nameOf(*node.base),
                                .range = node.base->range });
    if (!type)
        return {};
    auto const& known = _file.types[*type];
    if (std::holds_alternative<typedtree::RefType>(known))
    {
        useRef(*node.base);
        return { .shape = _shapes.part(base, 0) };
    }
    if (std::holds_alternative<typedtree::TupleType>(known))
    {
        constexpr auto Names = std::to_array<std::string_view>({ "fst", "snd", "trd" });
        auto index = static_cast<std::size_t>(
            std::ranges::distance(Names.begin(), std::ranges::find(Names, node.name)));
        if (index == Names.size())
            std::from_chars(node.name.data(), node.name.data() + node.name.size(), index);
        return { .shape = _shapes.part(base, index) };
    }
    auto const* const name = std::get_if<typedtree::NamedType>(&known);
    if (name == nullptr)
        return {}; // Such as `isSome`.
    auto const shapes = _shapes.field(*name, base, node.name);
    if (shapes.size() < 2)
        return { .shape = shapes.empty() ? PlainShape : shapes.front() };
    // A field that all cases of a union have.
    auto values = std::vector<std::pair<ShapeId, SourceRange>> {};
    for (auto const shape: shapes)
        values.emplace_back(shape, expr.range);
    auto const* const option = typeAt(expr.id);
    if (node.access == syntax::FieldAccess::Direct || option == nullptr)
        return { .shape = join(expr.id, values) };
    // Behind `?.` the type of the expression is the option around it.
    auto wrapped = _shapes.fresh(typeOf(expr.id));
    for (auto const& [shape, range]: values)
    {
        auto const isOption = _shapes[shape].kind == ShapeKind::Option;
        _shapes.flow(isOption ? shape : _shapes.make(ShapeKind::Option, { shape }), wrapped, range);
    }
    return { .shape = wrapped };
}

// }}}
// {{{ Operators

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::Unary const& node)
{
    auto const operand = walk(*node.operand).shape;
    if (node.op != syntax::UnaryOp::Propagate)
        return {};
    if (!_exits.empty() && operand != PlainShape)
        _exits.back().values.emplace_back(operand, node.operand->range);
    return { .shape = _shapes.part(operand, 0) };
}

EffectWalk::Value EffectWalk::assign(syntax::Expr const& expr, syntax::Binary const& node)
{
    if (_file.resolved.withoutEffect.contains(expr.id))
        return {};
    auto const value = walk(*node.right).shape;
    auto const& left = *node.left;
    if (auto const old = _ownership.ends.replaced.find(expr.id); old != _ownership.ends.replaced.end())
        countFinishing(finisherOf(old->second), nameOf(left), left.range);
    auto const* const target = targetOf(left.id);
    auto const* const builtin = target == nullptr ? nullptr : std::get_if<BuiltinRef>(target);
    if (builtin != nullptr && _catalogue.findProperty(builtin->name) != nullptr)
    {
        writeShellProperty(builtin->name, value, left.range);
        return {};
    }
    if (auto const* const topLevel = target == nullptr ? nullptr : std::get_if<TopLevelRef>(target))
    {
        auto const& binding = _file.resolved.bindings[std::to_underlying(topLevel->binding)];
        if (binding.kind == BindingKind::Getter || binding.kind == BindingKind::Setter)
        {
            writeOwnProperty(topLevel->binding, { value, node.right->range }, left);
            return {};
        }
        if (isVariable(*target))
        {
            if (binding.visibility == syntax::Visibility::Exported)
                exportVariable(nameOf(left), left.range);
            useVariable(binding.name, left.range, topLevel->binding);
            return {}; // It holds no function.
        }
    }
    if (auto const* const import = target == nullptr ? nullptr : std::get_if<ImportRef>(target))
    {
        if (isProperty(*import))
        {
            writeImportedProperty(*import, value, left.range);
            return {};
        }
        if (auto const* const variable = valueOf(*import);
            variable != nullptr && variable->visibility == syntax::Visibility::Exported)
            exportVariable(nameOf(left), left.range);
    }

    auto const* const type = typeAt(left.id);
    auto const isRef = type != nullptr && std::holds_alternative<typedtree::RefType>(*type)
                       && typeOf(left.id) != typeOf(node.right->id);
    if (isRef)
        _refInPlace = left.id;
    auto const place = walk(left).shape;
    if (isRef)
    {
        // `r <- x` changes what is in it. In `r.value <- x`, the field counts the ref already.
        useRef(left);
        _shapes.flow(value, _shapes.part(place, 0), node.right->range);
        return {};
    }
    _shapes.flow(value, place, node.right->range);
    return {};
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::Binary const& node)
{
    using enum syntax::BinaryOp;
    switch (node.op)
    {
        case Assign: return assign(expr, node);
        case Pipe: {
            noteRefArgument(expr);
            auto const value = walk(*node.left).shape;
            auto const kept = std::array { heldArgument(*node.left, value) };
            return withKept(pass(walk(*node.right), { value, node.left->range }, *node.right), kept);
        }
        case ComposeForward:
        case ComposeBackward: return compose(node);
        case Cons: {
            auto const list = _shapes.fresh(typeOf(expr.id));
            _shapes.flow(walk(*node.left).shape, _shapes.part(list, 0), node.left->range);
            _shapes.flow(walk(*node.right).shape, list, node.right->range);
            return { .shape = list };
        }
        case Append: {
            auto const values = std::array { std::pair { walk(*node.left).shape, node.left->range },
                                             std::pair { walk(*node.right).shape, node.right->range } };
            return { .shape = join(expr.id, values) };
        }
        case Default: {
            auto const values =
                std::array { std::pair { _shapes.part(walk(*node.left).shape, 0), node.left->range },
                             std::pair { walk(*node.right).shape, node.right->range } };
            return { .shape = join(expr.id, values) };
        }
        case Or:
        case And:
        case Equal:
        case NotEqual:
        case Less:
        case LessEqual:
        case Greater:
        case GreaterEqual:
        case Add:
        case Subtract:
        case Multiply:
        case Divide:
        case Remainder:
        case Power:
            std::ignore = walk(*node.left);
            std::ignore = walk(*node.right);
            return {};
    }
    std::unreachable();
}

// }}}
// {{{ Branches and blocks

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::If const& node)
{
    auto values = std::vector<std::pair<ShapeId, SourceRange>> {};
    for (auto const& branch: node.branches)
    {
        std::ignore = walk(*branch.condition);
        values.emplace_back(walk(*branch.body).shape, branch.body->range);
    }
    if (node.otherwise)
        values.emplace_back(walk(*node.otherwise).shape, node.otherwise->range);
    return { .shape = join(expr.id, values) };
}

void EffectWalk::walkArms(std::span<syntax::Arm const> arms,
                          ShapeId shape,
                          std::vector<std::pair<ShapeId, SourceRange>>& values)
{
    for (auto const& arm: arms)
    {
        bind(*arm.pattern, shape);
        walkIfAny(arm.guard);
        values.emplace_back(walk(*arm.body).shape, arm.body->range);
        if (auto const* const end = _ownership.findArm(arm.pattern->id))
            finishValues(*arm.pattern, end->finishes);
        finishNames(*arm.pattern);
    }
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::Match const& node)
{
    auto values = std::vector<std::pair<ShapeId, SourceRange>> {};
    walkArms(node.arms, walk(*node.subject).shape, values);
    return { .shape = join(expr.id, values) };
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& expr, syntax::TryWith const& node)
{
    _exits.emplace_back();
    auto const body = walk(*node.body).shape;
    auto const exit = std::move(_exits.back());
    _exits.pop_back();

    // The arms get what a `?` in the body leaves with, or the body itself if it gives an option or a result.
    auto const handled = _shapes.fresh(typeOf(node.arms.front().pattern->id));
    auto const* const type = typeAt(node.body->id);
    auto const isWrapped = type != nullptr
                           && (std::holds_alternative<typedtree::OptionType>(*type)
                               || std::holds_alternative<typedtree::ResultType>(*type));
    for (auto const& [each, range]: exit.values)
        _shapes.flow(_shapes.part(each, 1), _shapes.part(handled, 1), range);
    _shapes.flow(body, isWrapped ? handled : _shapes.part(handled, 0), node.body->range);

    auto values = std::vector<std::pair<ShapeId, SourceRange>> {};
    values.emplace_back(isWrapped ? _shapes.part(body, 0) : body, node.body->range);
    walkArms(node.arms, handled, values);
    return { .shape = join(expr.id, values) };
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::TryFinally const& node)
{
    auto const value = walk(*node.body);
    std::ignore = walk(*node.cleanup);
    return value;
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::LetIn const& node)
{
    std::visit([&](auto const& each) { visit(*node.definition, each, Level::Local); }, node.definition->node);
    return walk(*node.body);
}

EffectWalk::Value EffectWalk::visit(syntax::Expr const& /*expr*/, syntax::Block const& node)
{
    auto const all = std::span { node.statements };
    auto const* const last = all.empty() ? nullptr : std::get_if<syntax::ExprStmt>(&all.back()->node);
    visitAll(last == nullptr ? all : all.first(all.size() - 1), Level::Local);
    return last == nullptr ? Value {} : walk(*last->expr);
}

// }}}

} // namespace endo::frontend
