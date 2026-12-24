// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/ValueParts.hpp>
#include <frontend/check/ValueSources.hpp>
#include <frontend/syntax/LostNames.hpp>

/// The part of ValueSources about what is still somewhere when a function has returned.
namespace endo::frontend
{

using typedtree::LocalId;

namespace
{
    [[nodiscard]] syntax::Expr const& withoutParens(syntax::Expr const& expr)
    {
        auto const* source = &expr;
        while (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
            source = paren->inner.get();
        return *source;
    }

    /// @return The body of a function, or nothing if the expression is none that is written here.
    [[nodiscard]] syntax::Expr const* bodyOf(syntax::Expr const& expr)
    {
        if (auto const* const lambda = std::get_if<syntax::Lambda>(&expr.node))
            return lambda->body.get();
        auto const* const placeholders = std::get_if<syntax::PlaceholderLambda>(&expr.node);
        return placeholders == nullptr ? nullptr : placeholders->body.get();
    }

    /// @return Whether an expression is code that can run later.
    [[nodiscard]] bool isWrittenCode(syntax::Expr const& expr)
    {
        return bodyOf(expr) != nullptr || std::holds_alternative<syntax::Lazy>(expr.node)
               || std::holds_alternative<syntax::Seq>(expr.node);
    }
} // namespace

Stays ValueSources::staysAfter(syntax::Expr const& expr, std::span<LocalId const> locals)
{
    auto const stored = storedIn(flowIn(expr));
    auto result = Stays::Never;
    for (auto const local: locals)
    {
        auto const known = stored.find(nameOf(local));
        if (known == stored.end())
            continue;
        // Also the parameter of a function in the expression, as in `map (fun read -> read file) readers`.
        auto const isByCaller =
            !known->second.isSure && std::ranges::all_of(known->second.lentTo, [&](Name function) {
                return _parameters.contains(function);
            });
        if (!isByCaller)
            return Stays::Possibly;
        result = Stays::ByCaller;
    }
    return result;
}

Stays ValueSources::staysAfter(syntax::Expr const& expr, syntax::Pattern const& pattern)
{
    auto locals = std::vector<LocalId> {};
    syntax::forEachName(pattern, [&](syntax::Pattern const& name) {
        if (auto const* const local = _values.localOf(name.id))
            locals.push_back(*local);
    });
    return staysAfter(expr, locals);
}

// {{{ Sets of names

bool ValueSources::Stored::add(Stored const& other)
{
    auto const count = lentTo.size();
    auto const wasSure = std::exchange(isSure, isSure || other.isSure);
    lentTo.insert_range(other.lentTo);
    return isSure != wasSure || lentTo.size() != count;
}

bool ValueSources::canCarry(syntax::NodeId node)
{
    return _values.canGive(node) || _values.canHoldCode(node);
}

template <typename Part>
void ValueSources::addNames(Part const& part, InCode inCode, std::set<Name>& names)
{
    if constexpr (std::is_same_v<Part, syntax::Expr>)
    {
        if (std::holds_alternative<syntax::Placeholder>(part.node))
        {
            if (canCarry(part.id))
                names.insert(nameOf(part));
            return;
        }
        if (auto const* const local = _values.localOf(part.id))
        {
            if (canCarry(part.id))
                names.insert(nameOf(*local));
            return;
        }
        // What is only computed from a value does not have it. But code uses it when it runs.
        if (inCode == InCode::No && !canCarry(part.id))
            return;
        if (isWrittenCode(part))
            inCode = InCode::Yes;
    }
    syntax::forEachChild(part, [&](auto const& child) { addNames(child, inCode, names); });
}

std::set<ValueSources::Name> ValueSources::namesIn(syntax::Expr const& expr, InCode inCode)
{
    auto names = std::set<Name> {};
    addNames(expr, inCode, names);
    return names;
}

// }}}
// {{{ What an expression does with its values

ValueSources::Flow const& ValueSources::flowIn(syntax::Expr const& expr)
{
    if (auto const known = _flows.find(expr.id); known != _flows.end())
        return known->second;
    auto flow = Flow {};
    follow(expr, flow);
    return _flows.insert_or_assign(expr.id, std::move(flow)).first->second;
}

void ValueSources::addFlowIn(syntax::Expr const& body, Flow& flow)
{
    auto const& inside = flowIn(body);
    for (auto const& [name, stored]: inside.stored)
        flow.stored[name].add(stored);
    for (auto const& [holder, held]: inside.held)
        flow.held[holder].insert_range(held);
    flow.assigned.insert_range(inside.assigned);
    flow.defined.insert_range(inside.defined);
}

template <typename Part>
void ValueSources::follow(Part const& part, Flow& flow)
{
    auto const inside = [&](auto const& child) {
        follow(child, flow);
    };
    if constexpr (std::is_same_v<Part, syntax::Pattern>)
    {
        if (std::holds_alternative<syntax::NamePattern>(part.node))
            if (auto const* const local = _values.localOf(part.id))
                flow.defined.insert(nameOf(*local));
    }
    else if constexpr (std::is_same_v<Part, syntax::Expr>)
    {
        // Each function is followed once, also if it is an argument of a function.
        if (auto const* const body = bodyOf(part))
        {
            if (auto const* const lambda = std::get_if<syntax::Lambda>(&part.node))
                for (auto const& parameter: lambda->parameters)
                    inside(*parameter.pattern);
            addFlowIn(*body, flow);
            return;
        }
        if (calleeOf(_file, part) != nullptr)
        {
            followCall(part, flow);
            return;
        }
        if (auto const* const binary = std::get_if<syntax::Binary>(&part.node);
            binary != nullptr && binary->op == syntax::BinaryOp::Assign)
            followAssignment(*binary, flow);
        else if (auto const* const match = std::get_if<syntax::Match>(&part.node))
            for (auto const& arm: match->arms)
                noteHeld(*arm.pattern, *match->subject, InCode::No, flow);
        else if (auto const* const attempt = std::get_if<syntax::TryWith>(&part.node))
            for (auto const& arm: attempt->arms) // It can come from anywhere in the body.
                noteHeld(*arm.pattern, *attempt->body, InCode::Yes, flow);
        else if (auto const* const list = std::get_if<syntax::Comprehension>(&part.node))
            for (auto const& generator: list->generators)
                noteHeld(*generator.pattern, *generator.source, InCode::No, flow);
    }
    else if constexpr (std::is_same_v<Part, syntax::Stmt>)
    {
        if (auto const* const loop = std::get_if<syntax::For>(&part.node))
        {
            noteHeld(*loop->pattern, *loop->source, InCode::No, flow);
        }
        else if (auto const* const let = std::get_if<syntax::Let>(&part.node))
        {
            for (auto const& binding: let->bindings)
            {
                auto const isFunction = !binding.parameters.empty();
                noteHeld(*binding.target, *binding.body, isFunction ? InCode::Yes : InCode::No, flow);
                inside(*binding.target);
                for (auto const& parameter: binding.parameters)
                    inside(*parameter.pattern);
                auto const& body = withoutParens(*binding.body);
                if (isFunction && bodyOf(body) == nullptr)
                    addFlowIn(body, flow);
                else
                    inside(body);
            }
            return;
        }
    }
    syntax::forEachChild(part, inside);
}

void ValueSources::noteHeld(syntax::Pattern const& pattern,
                            syntax::Expr const& value,
                            InCode inCode,
                            Flow& flow)
{
    auto holders = std::vector<Name> {};
    syntax::forEachName(pattern, [&](syntax::Pattern const& name) {
        if (auto const* const local = _values.localOf(name.id); local != nullptr && canCarry(name.id))
            holders.push_back(nameOf(*local));
    });
    if (holders.empty())
        return;
    auto const names = namesIn(value, inCode);
    for (auto const holder: holders)
        flow.held[holder].insert_range(names);
}

void ValueSources::followAssignment(syntax::Binary const& assignment, Flow& flow)
{
    if (!canCarry(assignment.right->id))
        return;
    auto const names = namesIn(*assignment.right, InCode::No);
    auto const& target = withoutParens(*assignment.left);
    auto const* const local =
        std::holds_alternative<syntax::Name>(target.node) ? _values.localOf(target.id) : nullptr;
    if (local != nullptr)
    {
        flow.assigned.insert(nameOf(*local));
        flow.held[nameOf(*local)].insert_range(names);
        return;
    }
    // A `ref` can have other names, and a property can do anything.
    for (auto const name: names)
        flow.stored[name].isSure = true;
}

void ValueSources::followCall(syntax::Expr const& call, Flow& flow)
{
    auto const application = applicationOf(call);
    if (std::ranges::any_of(application.arguments,
                            [&](Argument const& argument) { return canCarry(argument.value->id); }))
    {
        auto const function = rootFunction(*application.function);
        for (auto const& argument: application.arguments)
        {
            if (!canCarry(argument.value->id))
                continue;
            auto const stored = storedAs(function, argument.parameter, application.arguments);
            if (stored == Stored {})
                continue;
            for (auto const name: namesIn(*argument.value, InCode::No))
                flow.stored[name].add(stored);
        }
    }
    for (auto const& argument: application.arguments)
        follow(*argument.value, flow);
    // What stands in front of the dot is one of the arguments.
    if (!_file.members.contains(application.function->id))
        follow(*application.function, flow);
}

std::map<ValueSources::Name, ValueSources::Stored> ValueSources::storedIn(Flow const& flow)
{
    auto stored = flow.stored;
    // Something around the expression can still use what it assigns to a name from there.
    for (auto const name: flow.assigned)
        if (!flow.defined.contains(name))
            stored[name].isSure = true;
    auto left = stored | std::views::keys | std::ranges::to<std::vector>();
    while (!left.empty())
    {
        auto const holder = left.back();
        left.pop_back();
        auto const held = flow.held.find(holder);
        if (held == flow.held.end())
            continue;
        auto const known = stored.at(holder);
        for (auto const name: held->second)
            if (stored[name].add(known))
                left.push_back(name);
    }
    return stored;
}

// }}}
// {{{ What a function does with its arguments

ValueSources::Storage ValueSources::storageOf(std::map<Name, std::size_t> const& numbers,
                                              std::size_t count,
                                              syntax::Expr const& body)
{
    auto const stored = storedIn(flowIn(body));
    auto result = Storage {};
    result.parameters.resize(count);
    for (auto const& [name, number]: numbers)
        if (auto const known = stored.find(name); known != stored.end())
            result.parameters[number].add(known->second, numbers);
    return result;
}

ValueSources::Storage ValueSources::storageOf(std::span<syntax::Pattern const* const> parameters,
                                              syntax::Expr const& body)
{
    auto numbers = std::map<Name, std::size_t> {};
    for (auto const& [number, parameter]: std::views::zip(std::views::iota(std::size_t { 0 }), parameters))
        syntax::forEachName(*parameter, [&](syntax::Pattern const& name) {
            if (auto const* const local = _values.localOf(name.id))
                numbers.emplace(nameOf(*local), number);
        });
    return storageOf(numbers, parameters.size(), body);
}

void ValueSources::StoredParameter::add(Stored const& stored, std::map<Name, std::size_t> const& numbers)
{
    argument.canBeStored = argument.canBeStored || stored.isSure;
    for (auto const function: stored.lentTo)
    {
        auto const number = numbers.find(function);
        if (number == numbers.end())
            lentTo.insert(function);
        else if (number->second < StoredArgument::MaxParameters)
            argument.lentTo |= uint32_t { 1 } << number->second;
        else
            argument.canBeStored = true;
    }
}

ValueSources::Stored ValueSources::storedAs(Function const& function,
                                            std::size_t parameter,
                                            std::span<Argument const> arguments)
{
    auto const& [parameters, others] = function.storage;
    if (parameter >= parameters.size())
        return others;
    auto const& known = parameters[parameter];
    auto result = Stored { .isSure = known.argument.canBeStored, .lentTo = known.lentTo };
    for (auto const number: std::views::iota(std::size_t { 0 }, StoredArgument::MaxParameters))
    {
        if (((known.argument.lentTo >> number) & 0b1) == 0)
            continue;
        auto const given = std::ranges::find(arguments, number, &Argument::parameter);
        // The function that takes the argument may only come with a later call.
        result.add(given == arguments.end() ? Stored { .isSure = true, .lentTo = {} }
                                            : storedBy(*given->value));
    }
    return result;
}

ValueSources::Stored ValueSources::storedBy(syntax::Expr const& value)
{
    if (!_values.isFunction(value.id))
    {
        // It has the function in it.
        auto const* const local = rootLocalOf(_file, value);
        return local == nullptr ? Stored { .isSure = true, .lentTo = {} }
                                : Stored { .isSure = false, .lentTo = { nameOf(local->local) } };
    }
    auto const [parameters, others] = functionIn(value).storage;
    auto count = std::size_t { 0 };
    auto const* type = typeOfNode(_file, value.id);
    while (type != nullptr && std::holds_alternative<typedtree::FunctionType>(*type))
    {
        ++count;
        type = &_file.types[std::get<typedtree::FunctionType>(*type).result];
    }
    auto result = count > parameters.size() ? others : Stored {};
    for (auto const& [argument, lentTo]: parameters)
        result.add({ .isSure = argument.canBeStored || argument.lentTo != 0, .lentTo = lentTo });
    return result;
}

ValueSources::Storage ValueSources::storageOfRest(Function const& function,
                                                  std::span<Argument const> arguments)
{
    auto result = Storage { .parameters = {}, .others = function.storage.others };
    for (auto const number: std::views::iota(std::size_t { 0 }, function.storage.parameters.size()))
    {
        if (std::ranges::contains(arguments, number, &Argument::parameter))
            continue;
        auto [isSure, lentTo] = storedAs(function, number, arguments);
        result.parameters.push_back(
            { .argument = { .canBeStored = isSure, .lentTo = 0 }, .lentTo = std::move(lentTo) });
    }
    return result;
}

ValueSources::Storage ValueSources::storageOfBoth(Storage first, Function const& second)
{
    // The second function gets what the first one gives, and that can have each argument in it.
    auto const next = storedAs(second, 0, {});
    first.others.add(next);
    for (auto& parameter: first.parameters)
        parameter.add(next, {});
    return first;
}

// }}}

} // namespace endo::frontend
