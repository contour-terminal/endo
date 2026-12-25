// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/CallArguments.hpp>
#include <frontend/check/Inferrer.hpp>
#include <frontend/check/NumberText.hpp>
#include <frontend/syntax/Table.hpp>

/// Names and expressions.
namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;

    template <typename... Visitors>
    struct Overloaded: Visitors...
    {
        using Visitors::operator()...;
    };

    /// The type of a literal with a unit.
    struct QuantityType
    {
        syntax::Quantity quantity; ///< What the unit measures.
        std::string_view name;     ///< The type in the catalogue.
    };

    constexpr auto QuantityTypes = std::to_array<QuantityType>({
        { .quantity = syntax::Quantity::Size, .name = "Size" },
        { .quantity = syntax::Quantity::Time, .name = "TimeSpan" },
    });
} // namespace

Inferrer::Inferrer(ResolvedFile const& file,
                   Catalogue const& catalogue,
                   ModuleExports const& imported,
                   DeclaredTypes& declared,
                   Unifier& unifier,
                   TypeErrors& errors):
    _file { file },
    _catalogue { catalogue },
    _imported { imported },
    _declared { declared },
    _unifier { unifier },
    _errors { errors },
    _builtins { catalogue, unifier },
    _aliases { declared, unifier }
{
    _result.typeOf.resize(file.file.nodeCount);
    _topLevel.resize(file.bindings.size());
    _result.commands = commandPlacesIn(file.file);
}

// {{{ Names

Target const* Inferrer::targetOf(syntax::NodeId node) const
{
    auto const target = _file.targets.find(node);
    return target == _file.targets.end() ? nullptr : &target->second;
}

void Inferrer::define(syntax::NodeId pattern, Definition definition)
{
    _result.definitions.insert_or_assign(pattern, definition.scheme);
    auto const* const target = targetOf(pattern);
    if (target == nullptr)
        return;
    if (auto const* const local = std::get_if<LocalRef>(target))
    {
        _locals.insert_or_assign(local->local, std::move(definition));
    }
    else if (auto const* const topLevel = std::get_if<TopLevelRef>(target))
    {
        auto const& binding = _file.bindings[std::to_underlying(topLevel->binding)];
        if (binding.kind == BindingKind::Function)
            _functionsByName.insert_or_assign(binding.name, topLevel->binding);
        _topLevel[std::to_underlying(topLevel->binding)] = std::move(definition);
    }
}

Inferrer::Definition const* Inferrer::definitionOf(Target const& target) const
{
    if (auto const* const local = std::get_if<LocalRef>(&target))
    {
        auto const known = _locals.find(local->local);
        return known == _locals.end() ? nullptr : &known->second;
    }
    if (auto const* const import = std::get_if<ImportRef>(&target))
    {
        auto const known = _importedValues.find(*import);
        return known == _importedValues.end() ? nullptr : &known->second;
    }
    if (std::holds_alternative<ConditionRef>(target))
        return _clauseResult ? &*_clauseResult : nullptr;
    auto const* const topLevel = std::get_if<TopLevelRef>(&target);
    if (topLevel == nullptr)
        return nullptr;
    auto const& known = _topLevel[std::to_underlying(topLevel->binding)];
    return known ? &*known : nullptr;
}

InferredScheme const* Inferrer::schemeOf(Target const& target)
{
    return std::visit(Overloaded {
                          [&](BuiltinRef const& ref) { return _builtins.value(ref.name); },
                          [&](CaseRef const& ref) { return caseScheme(ref); },
                          [&](TypeRef const& ref) { return schemeOfType(ref); },
                          [&](TryRef const& ref) -> InferredScheme const* {
                              auto const* const alias =
                                  _declared.findAlias({ .module = ref.type.module, .name = ref.type.name });
                              return alias == nullptr ? nullptr : &alias->tryToMake;
                          },
                          // Without a definition: it had an error. A ConditionRef belongs to a condition, and
                          // these are not looked at yet.
                          [&](auto const& ref) -> InferredScheme const* {
                              auto const* const definition = definitionOf(ref);
                              return definition == nullptr ? nullptr : &definition->scheme;
                          },
                      },
                      target);
}

InferredScheme const* Inferrer::schemeOfType(TypeRef const& type)
{
    if (auto const* const alias = _declared.findAlias({ .module = type.module, .name = type.name }))
        return &alias->make;
    // Any other type that can be called is a number type, unless its declaration has an error.
    auto const primitive = type.module == BuiltinModule ? primitiveNamed(type.name) : std::nullopt;
    return primitive ? &_builtins.conversion(*primitive) : nullptr;
}

void Inferrer::use(syntax::Expr const& expr, TermId expected)
{
    auto const* const target = targetOf(expr.id);
    if (target == nullptr)
    {
        giveUp(expr, expected);
        return;
    }
    auto const* const scheme = schemeOf(*target);
    if (scheme == nullptr)
    {
        giveUp(expr, expected);
        return;
    }
    if (auto const* const definition = definitionOf(*target); definition != nullptr && definition->open)
        _openUses.push_back({ .node = expr.id, .definition = *definition->open });

    auto type = _unifier.instantiate(*scheme, _level);
    if (!type.variables.empty())
        _result.typeArguments.insert_or_assign(expr.id, std::move(type.variables));
    give(expr, expected, type.type);
}

// }}}
// {{{ Helpers

void Inferrer::give(syntax::Expr const& expr, TermId expected, TermId actual)
{
    // A `|>` does not say what the function does with its argument. The function itself does, and who looks
    // at the call later has to see that.
    auto const known = _aliases.plain(actual);
    if (_pipedInto.contains(expr.id) && _unifier.kind(expected) == TermKind::Function
        && _unifier.kind(known) == TermKind::Function)
    {
        expected = _unifier.function(
            _unifier.part(expected, 0), _unifier.part(expected, 1), _unifier.passingOf(known));
        _result.typeOf[std::to_underlying(expr.id)] = expected;
    }
    auto const result = _aliases.fit(expected, actual);
    if (result)
        return;
    if (reportMissingConversion(expr, expected, actual) || reportEnd(expr, expected, actual))
    {
        _unifier.giveUp(actual);
        giveUp(expr, expected);
        return;
    }

    // Behind a `|>`, what is wrong is mostly the value in front of it.
    auto const piped = _pipedInto.find(expr.id);
    auto const areFunctions =
        _unifier.kind(expected) == TermKind::Function && _unifier.kind(actual) == TermKind::Function;
    if (piped != _pipedInto.end() && areFunctions)
    {
        auto const value = _unifier.part(expected, 0);
        auto const parameter = _unifier.part(actual, 0);
        if (auto const fitting = _aliases.fit(parameter, value); !fitting)
        {
            _errors.mismatch(*piped->second, parameter, value, fitting.error());
            _unifier.giveUp(actual);
            giveUp(expr, expected);
            return;
        }
    }
    _errors.mismatch(expr, expected, actual, result.error());
    _unifier.giveUp(actual);
    giveUp(expr, expected);
}

void Inferrer::giveUp(syntax::Expr const& expr, TermId expected)
{
    _result.typeOf[std::to_underlying(expr.id)] = _unifier.any();
    _unifier.giveUp(expected);
}

void Inferrer::limit(syntax::Expr const& expr, TermId type, TypeLimit limit)
{
    auto const result = _unifier.limit(type, limit);
    if (result)
        return;
    _errors.mismatch(expr, type, type, result.error());
    _unifier.giveUp(type);
}

// }}}
// {{{ Expressions

void Inferrer::check(syntax::Expr const& expr, TermId expected)
{
    _result.typeOf[std::to_underlying(expr.id)] = expected;
    std::visit([&](auto const& node) { visit(expr, node, expected); }, expr.node);
}

TermId Inferrer::infer(syntax::Expr const& expr)
{
    auto const type = fresh();
    check(expr, type);
    return type;
}

void Inferrer::visit(syntax::Expr const& expr, syntax::NumberLit const& node, TermId expected)
{
    if (node.unit)
    {
        auto const quantity = syntax::UnitInfos.at(std::to_underlying(*node.unit)).quantity;
        auto const* const type = syntax::findRow(QuantityTypes, quantity, &QuantityType::quantity);
        auto const name = std::string { type->name };
        if (!fits(node.text, *node.unit))
            _errors.report(
                expr.range, std::format("this does not fit in {}", name), "write a smaller number");
        give(expr, expected, _unifier.named({ .module = std::string { BuiltinModule }, .name = name }, {}));
        return;
    }
    // In a clause, whole numbers have no limits.
    if (_clauses > 0 && formOf(node.text) == NumberForm::Whole && !fits(node.text, Primitive::I64))
    {
        give(expr, expected, primitive(Primitive::BigInt));
        return;
    }
    auto const type = freshNumber(formOf(node.text) == NumberForm::Whole ? WholeNumbers : Fractions);
    _numbers.emplace_back(&expr, type);
    give(expr, expected, type);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::StringLit const& /*node*/, TermId expected)
{
    give(expr, expected, primitive(Primitive::Str));
}

void Inferrer::visit(syntax::Expr const& expr, syntax::BoolLit const& /*node*/, TermId expected)
{
    give(expr, expected, primitive(Primitive::Bool));
}

void Inferrer::visit(syntax::Expr const& expr, syntax::UnitLit const& /*node*/, TermId expected)
{
    give(expr, expected, primitive(Primitive::Unit));
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Name const& /*node*/, TermId expected)
{
    use(expr, expected);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::BuiltinName const& /*node*/, TermId expected)
{
    use(expr, expected);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::ValueParameter const& node, TermId expected)
{
    for (auto const& known: _tickNames | std::views::reverse)
        if (auto const value = known.values.find(node.name); value != known.values.end())
        {
            give(expr, expected, value->second);
            return;
        }
    _errors.report(expr.range,
                   std::format("the value '{} is not known here", node.name),
                   "name it in the type of a parameter in front of this");
    giveUp(expr, expected);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::ValueFulfils const& node, TermId expected)
{
    check(*node.value, _unifier.variable(_level));
    auto const* const target = targetOf(node.type);
    auto const* const name = target == nullptr ? nullptr : std::get_if<TypeRef>(target);
    auto const* const parameters =
        name == nullptr ? nullptr : _declared.parametersOf({ .module = name->module, .name = name->name });
    auto types = std::vector<TermId> {};
    if (parameters != nullptr)
        for (auto const& type: *parameters)
            if (type)
                types.push_back(_aliases.plain(*type));
    // They are computed like in the program, and not as `bigint` like the rest of a clause.
    auto const clauses = std::exchange(_clauses, 0);
    // A wrong number of arguments has been reported at the type.
    for (auto const& [index, value]: std::views::enumerate(node.values))
        if (auto const place = static_cast<std::size_t>(index); place < types.size())
            check(*value, types[place]);
        else
            check(*value, _unifier.any());
    _clauses = clauses;
    give(expr, expected, primitive(Primitive::Bool));
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Placeholder const& /*node*/, TermId expected)
{
    if (_placeholders.empty())
    {
        giveUp(expr, expected);
        return;
    }
    give(expr, expected, _placeholders.back());
}

void Inferrer::visit(syntax::Expr const& expr, syntax::PlaceholderLambda const& node, TermId expected)
{
    auto const parameter = fresh();
    auto const result = fresh();
    auto const type = _unifier.function(parameter, result);
    expect(expected, type);
    _placeholders.push_back(parameter);
    within({ .kind = ExitKind::Function, .type = result }, [&] { check(*node.body, result); });
    _placeholders.pop_back();
    give(expr, expected, type);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Paren const& node, TermId expected)
{
    if (auto const piped = _pipedInto.find(expr.id); piped != _pipedInto.end())
        _pipedInto.emplace(node.inner->id, piped->second);
    if (node.lending)
    {
        // The function writes to it, so the types have to be the same. One that allows more is not enough.
        auto const type = infer(*node.inner);
        if (_unifier.unify(expected, type))
            return;
        auto write = TermWriter { _unifier };
        _errors.report(node.inner->range,
                       std::format("the function changes {}, and this is {}", write(expected), write(type)),
                       "use a variable of the same type");
        return;
    }
    check(*node.inner, expected);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Tuple const& node, TermId expected)
{
    auto parts = std::vector<TermId> {};
    for ([[maybe_unused]] auto const& element: node.elements)
        parts.push_back(fresh());
    auto const type = _unifier.make(TermKind::Tuple, parts);
    expect(expected, type);
    for (auto const& [element, part]: std::views::zip(node.elements, parts))
        check(*element, part);
    give(expr, expected, type);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::List const& node, TermId expected)
{
    if (node.elements.size() == 1 && std::holds_alternative<syntax::Range>(node.elements.front()->node))
    {
        check(*node.elements.front(), expected);
        return;
    }
    auto type = elementOf(expected, TermKind::List);
    for (auto const& each: node.elements)
    {
        auto const [both, actual] = inferNext(*each, type);
        if (!both)
            give(*each, type, actual);
        else
            type = *both;
    }
    give(expr, expected, _unifier.make(TermKind::List, { type }));
}

/// The type of a range is the list, not that of its bounds.
void Inferrer::visit(syntax::Expr const& expr, syntax::Range const& node, TermId expected)
{
    auto element = inferPlain(*node.first);
    auto const isText = _unifier.is(element, Primitive::Str) && !node.step;
    if (!isText)
    {
        auto const number = freshNumber(FixedIntegers);
        give(*node.first, number, element);
        element = number;
    }
    if (node.step)
        check(*node.step, element);
    check(*node.last, element);
    give(expr, expected, _unifier.make(TermKind::List, { element }));
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Interpolation const& node, TermId expected)
{
    for (auto const& part: node.parts)
        std::ignore = infer(*part);
    give(expr, expected, primitive(Primitive::Str));
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Index const& node, TermId expected)
{
    check(*node.base, _unifier.make(TermKind::List, { expected }));
    check(*node.index, primitive(Primitive::I64));
    std::ignore = expr;
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Field const& node, TermId expected)
{
    if (targetOf(expr.id) != nullptr)
    {
        use(expr, expected);
        return;
    }
    if (node.access == syntax::FieldAccess::Optional)
    {
        optionalField(expr, node, expected);
        return;
    }
    auto const base = infer(*node.base);
    if (auto const member = memberOf(expr, node, base))
        give(expr, expected, *member);
    else
        giveUp(expr, expected);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Lambda const& node, TermId expected)
{
    auto parameters = std::vector<TermId> {};
    for (auto const& parameter: node.parameters)
        parameters.push_back(parameterType(parameter));
    auto const result = typeOr(node.type, fresh());
    auto type = result;
    for (auto const& [written, parameter]: std::views::zip(node.parameters, parameters) | std::views::reverse)
        type = _unifier.function(parameter, type, written.passing);
    expect(expected, type);
    for (auto const& [parameter, parameterTerm]: std::views::zip(node.parameters, parameters))
        bind(*parameter.pattern, parameterTerm, mutabilityOf(parameter));
    checkClauses(node.clauses, result);
    within({ .kind = ExitKind::Function, .type = result }, [&] { check(*node.body, result); });
    give(expr, expected, type);
}

void Inferrer::visit(syntax::Expr const& /*expr*/, syntax::LetIn const& node, TermId expected)
{
    statement(*node.definition);
    check(*node.body, expected);
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Block const& node, TermId expected)
{
    auto const all = std::span { node.statements };
    auto const* const last = all.empty() ? nullptr : std::get_if<syntax::ExprStmt>(&all.back()->node);
    visitAll(last == nullptr ? all : all.first(all.size() - 1));
    if (last != nullptr)
        check(*last->expr, expected);
    else
        give(expr, expected, primitive(Primitive::Unit));
}

void Inferrer::visit(syntax::Expr const& /*expr*/, syntax::Unreachable const& /*node*/, TermId /*expected*/)
{
    // It has every type.
}

void Inferrer::visit(syntax::Expr const& expr, syntax::ErrorExpr const& /*node*/, TermId expected)
{
    giveUp(expr, expected);
}

// }}}
// {{{ Calls

std::optional<Inferrer::Step> Inferrer::stepOf(TermId type)
{
    type = _aliases.plain(type);
    auto const kind = _unifier.kind(type);
    if (kind == TermKind::Any)
        return Step { .parameter = _unifier.any(), .result = _unifier.any() };
    if (kind == TermKind::Variable)
        expect(type, _unifier.function(fresh(), fresh()));
    if (_unifier.kind(type) != TermKind::Function)
        return std::nullopt;
    return Step { .parameter = _unifier.part(type, 0), .result = _unifier.part(type, 1) };
}

std::optional<uint32_t> Inferrer::fixedArgumentsOf(syntax::Expr const& callee) const
{
    auto const* const target = targetOf(callee.id);
    auto const* const definition = target == nullptr ? nullptr : definitionOf(*target);
    return definition == nullptr ? std::nullopt : definition->fixedArguments;
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Call const& node, TermId expected)
{
    auto const callee = infer(*node.callee);
    auto const fixedArguments = fixedArgumentsOf(*node.callee);
    auto const arguments = argumentsOf(node, fixedArguments);
    if (arguments.empty())
        check(*node.arguments.front(), primitive(Primitive::Unit));
    auto const* const target = targetOf(node.callee->id);
    auto const neverReturns = target != nullptr && isExit(*target);
    auto type = callee;
    auto parameters = std::vector<TermId> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, arguments.size()))
    {
        if (fixedArguments && index >= *fixedArguments)
            break;
        // The result of `exit` has any type, also that of a function, but there is never one to call.
        auto const step = neverReturns && index > 0 ? std::nullopt : stepOf(type);
        if (!step)
        {
            auto const given =
                node.arguments
                | std::views::transform([this](auto const& argument) { return infer(*argument); })
                | std::ranges::to<std::vector>();
            auto const isNested = index == 1 && !fixedArguments;
            tooManyArguments(node,
                             index,
                             type,
                             isNested ? nestedCallHint(node, parameters.front(), given.front())
                                      : std::string {});
            _unifier.giveUp(callee);
            for (auto const argument: given)
                _unifier.giveUp(argument);
            giveUp(expr, expected);
            return;
        }
        parameters.push_back(step->parameter);
        type = step->result;
    }
    if (fixedArguments && arguments.size() >= *fixedArguments)
    {
        // The other arguments, maybe none, are the elements of the list.
        auto const element = fresh();
        auto const step = stepOf(type);
        expect(step->parameter, _unifier.make(TermKind::List, { element }));
        parameters.resize(arguments.size(), element);
        if (arguments.size() == *fixedArguments)
            _emptyRests.push_back(element);
        type = step->result;
    }

    // What is expected of the result can tell what the arguments are, as in `xs |> map (fun x -> …)`.
    if (_unifier.kind(expected) != TermKind::Variable)
        expect(expected, type);
    checkArguments(arguments, parameters);
    give(expr, expected, type);
}

/// Several arguments can have the type that a type variable stands for, as in `max p 80`. If one of them has
/// a type with a condition, the variable gets its type only when the others are known too.
void Inferrer::checkArguments(std::span<syntax::ExprPtr const> arguments, std::span<TermId const> parameters)
{
    /// An argument whose type is known, but not yet that of the parameter.
    struct Waiting
    {
        syntax::Expr const* argument;
        TermId parameter;
        TermId type;
    };

    auto waiting = std::vector<Waiting> {};
    for (auto const& [argument, parameter]: std::views::zip(arguments, parameters))
    {
        if (!_declared.hasAliases() || _unifier.kind(parameter) != TermKind::Variable)
        {
            check(*argument, parameter);
            continue;
        }
        auto const type = infer(*argument);
        if (_aliases.isIn(type))
            waiting.push_back({ .argument = argument.get(), .parameter = parameter, .type = type });
        else
            give(*argument, parameter, type);
    }
    for (auto const& first: waiting)
    {
        if (_unifier.kind(first.parameter) != TermKind::Variable)
            continue;
        auto common = std::optional { first.type };
        for (auto const& other: waiting)
            if (common && _unifier.resolve(other.parameter) == _unifier.resolve(first.parameter))
                common = _aliases.join(*common, other.type);
        if (common)
            expect(first.parameter, *common);
    }
    for (auto const& each: waiting)
        give(*each.argument, each.parameter, each.type);
}

std::string Inferrer::nestedCallHint(syntax::Call const& call, TermId parameter, TermId argument)
{
    if (_unifier.kind(argument) != TermKind::Function || _unifier.kind(parameter) == TermKind::Function)
        return {};
    auto inner = std::string {};
    for (auto const& each: call.arguments)
        inner += std::format("{}{}", inner.empty() ? "" : " ", shortCode(*each));
    return std::format("write {} ({})", shortCode(*call.callee), inner);
}

void Inferrer::tooManyArguments(syntax::Call const& call, std::size_t taken, TermId type, std::string hint)
{
    if (taken > 0)
    {
        _errors.report(call.arguments[taken]->range,
                       std::format("this argument is too much: the function takes {}", taken),
                       std::move(hint));
        return;
    }
    auto write = TermWriter { _unifier };
    _errors.report(
        call.callee->range,
        std::format("this is no function, so it cannot take an argument; its type is {}", write(type)));
}

// }}}

} // namespace endo::frontend
