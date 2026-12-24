// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <functional>
#include <ranges>
#include <set>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/check/KeptValues.hpp>
#include <frontend/check/ValueParts.hpp>
#include <frontend/check/ValueSources.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

using typedtree::LocalId;

namespace
{
    template <typename... Visitors>
    struct Overloaded: Visitors...
    {
        using Visitors::operator()...;
    };

    /// More rounds than any recursive function needs, since each one makes at least one answer less sure.
    constexpr auto MaxRounds = 1000;

    /// @return How often a value is in a result of which one path or another one is taken.
    [[nodiscard]] Kept eitherOf(Kept left, Kept right)
    {
        if (left == right || right == Kept::Nothing)
            return left;
        if (left == Kept::Nothing)
            return right;
        auto const is = [&](Kept one, Kept other) {
            return (left == one && right == other) || (left == other && right == one);
        };
        if (left == Kept::Unsure || right == Kept::Unsure)
            return Kept::Unsure;
        if (is(Kept::Once, Kept::ByFunction))
            return Kept::ByFunction;
        return left == Kept::ByFunction || right == Kept::ByFunction ? Kept::Unsure : Kept::Partly;
    }

    /// @return How often a value is in a result that has two others in it, which can have it in them.
    [[nodiscard]] Kept bothOf(Kept left, Kept right)
    {
        auto const isNone = [](Kept kept) {
            return kept == Kept::Nothing || kept == Kept::Never;
        };
        if (isNone(left))
            return isNone(right) ? eitherOf(left, right) : right;
        return isNone(right) ? left : Kept::Unsure;
    }

    /// @return How often something is given on that has several parts, by how often each of them is.
    [[nodiscard]] Kept togetherOf(Kept left, Kept right)
    {
        if (left == Kept::Nothing || right == Kept::Nothing)
            return left == Kept::Nothing ? right : left;
        auto const kept = eitherOf(left, right);
        return kept == Kept::Partly ? Kept::Unsure : kept;
    }

    /// @return How often a value is in something that has another one so often, in which it is.
    [[nodiscard]] Kept within(Kept outer, Kept inner)
    {
        if (inner == Kept::Nothing || inner == Kept::Never)
            return inner;
        if (outer == Kept::Once || outer == Kept::Nothing || outer == Kept::Never)
            return outer == Kept::Once ? inner : outer;
        return inner == Kept::Once ? outer : Kept::Unsure;
    }

    [[nodiscard]] bool isThere(Kept kept)
    {
        return kept != Kept::Nothing && kept != Kept::Never;
    }

    /// @return The same if nobody can see the paths on which the value is there.
    [[nodiscard]] Kept withoutPaths(Kept kept)
    {
        return kept == Kept::Partly ? Kept::Unsure : kept;
    }

    [[nodiscard]] syntax::Expr const& withoutParens(syntax::Expr const& expr)
    {
        auto const* source = &expr;
        while (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
            source = paren->inner.get();
        return *source;
    }

    /// @return Each `_` in the body of a function that is written with them.
    void addPlaceholders(syntax::Expr const& part, std::vector<syntax::Expr const*>& found)
    {
        if (std::holds_alternative<syntax::Placeholder>(part.node))
            found.push_back(&part);
        else if (!std::holds_alternative<syntax::PlaceholderLambda>(part.node))
            syntax::forEachChild(part, [&]<typename Child>(Child const& child) {
                if constexpr (std::is_same_v<Child, syntax::Expr>)
                    addPlaceholders(child, found);
            });
    }

    /// @return Whether the body of a function is nothing but `unreachable`.
    [[nodiscard]] bool isUnreachable(syntax::Expr const& body)
    {
        auto const* source = &withoutParens(body);
        while (auto const* const block = std::get_if<syntax::Block>(&source->node))
        {
            auto const* const only = block->statements.size() == 1
                                         ? std::get_if<syntax::ExprStmt>(&block->statements.front()->node)
                                         : nullptr;
            if (only == nullptr)
                return false;
            source = &withoutParens(*only->expr);
        }
        return std::holds_alternative<syntax::Unreachable>(source->node);
    }

    [[nodiscard]] std::vector<syntax::Pattern const*> patternsOf(
        std::span<syntax::Parameter const> parameters)
    {
        return parameters | std::views::transform([](auto const& each) { return each.pattern.get(); })
               | std::ranges::to<std::vector<syntax::Pattern const*>>();
    }
} // namespace

// {{{ Questions

ValueSources::ValueSources(TypedFile const& file, OwnedValues& values): _file { file }, _values { values }
{
    for (auto const& statement: file.resolved.file.statements)
    {
        auto functions = std::vector<Source> {};
        collect(*statement, functions);
        examine(functions);
    }
    _held.clear();
    _flows.clear();
}

Origin ValueSources::originOf(syntax::Expr const& expr)
{
    auto const& held = heldIn(expr);
    auto owner = held.owner;
    auto isSure = !held.isUnsure && !held.isCircle;
    auto const isOutside = !owner.empty();
    for (auto const& local: held.locals | std::views::values)
    {
        if (!isThere(local.kept))
            continue;
        if (local.isFunction)
            isSure = false;
        else if (owner.empty())
            owner = local.text;
    }
    auto const isOwned = !owner.empty();
    auto kind = isOwned ? Origin::Kind::Belongs : Origin::Kind::New;
    if (!isSure || (isOwned && held.hasNew))
        kind = Origin::Kind::NotSure;
    return { .kind = kind, .hasNew = held.hasNew, .owner = std::move(owner), .isOutside = isOutside };
}

Kept ValueSources::keptIn(syntax::Expr const& expr, std::span<LocalId const> locals)
{
    auto const& held = heldIn(expr);
    auto kept = Kept::Never;
    for (auto const local: locals)
        if (auto const found = held.locals.find(nameOf(local)); found != held.locals.end())
            kept = bothOf(kept, found->second.kept);
    // In front of the arm or block, there is no function that could tell more.
    return kept == Kept::ByFunction ? Kept::Unsure : kept;
}

bool ValueSources::isGivenByCallerOnly(syntax::Expr const& expr, std::span<LocalId const> locals)
{
    auto const& held = heldIn(expr);
    return !_values.holdsKind(expr.id) && std::ranges::all_of(locals, [&](LocalId local) {
        auto const found = held.locals.find(nameOf(local));
        return found == held.locals.end() || !isThere(found->second.kept) || found->second.isByCaller;
    });
}

std::vector<syntax::Expr const*> ValueSources::givenOnBy(syntax::Expr const& call)
{
    auto const application = applicationOf(call);
    if (application.function == nullptr || !_values.canHold(call.id))
        return {};
    auto const function = rootFunction(*application.function);
    auto const byFunctions = keptByFunctions(application);
    auto found = std::vector<syntax::Expr const*> {};
    for (auto const& argument: application.arguments)
        if (!_values.isFunction(argument.value->id) && _values.canHold(argument.value->id)
            && keptAs(function, argument, byFunctions) == Kept::Once)
            found.push_back(argument.value);
    return found;
}

std::unordered_map<syntax::NodeId, ResultSources> ValueSources::functions() const
{
    auto result = std::unordered_map<syntax::NodeId, ResultSources> {};
    for (auto const& [node, function]: _functions)
    {
        auto const& [given, parameters, storage] = function;
        auto const isLocal = !std::ranges::contains(_file.resolved.bindings, node, &ResolvedBinding::node);
        // A local function can give a value of the code around it.
        auto const isOfNames = isLocal
                               && std::ranges::all_of(given.locals | std::views::values,
                                                      [](auto const& each) { return !each.isFunction; });
        auto sources = ResultSources {
            .hasNew = given.hasNew,
            .isUnsure = given.isUnsure || given.isCircle || (!given.locals.empty() && !isOfNames),
            .owner = given.owner.empty() && !given.locals.empty() && isOfNames
                         ? std::string { given.locals.begin()->second.text }
                         : given.owner,
            .parameters = parameters,
            .stored = {},
        };
        // Nobody can look into the functions around it, so a parameter without an entry is not sure.
        sources.stored.assign(parameters.size(), { .canBeStored = true });
        for (auto const& [stored, parameter]: std::views::zip(sources.stored, storage.parameters))
            stored = { .canBeStored = parameter.argument.canBeStored || !parameter.lentTo.empty(),
                       .lentTo = parameter.argument.lentTo };
        for (auto& kept: sources.parameters)
            if (given.isCircle)
                kept = Kept::Unsure;
            else if (kept == Kept::Nothing)
                kept = Kept::Never;
        result.emplace(node, std::move(sources));
    }
    return result;
}

// }}}
// {{{ The functions of the file

void ValueSources::define(syntax::Pattern const& name, bool isFunction)
{
    auto definition = Definition { .text = std::get<syntax::NamePattern>(name.node).name,
                                   .function = isFunction ? std::optional { name.id } : std::nullopt };
    if (auto const known = _named.find(name.id); known != _named.end())
        definition.value = known->second;
    if (auto const* const local = _values.localOf(name.id))
        _locals.insert_or_assign(*local, definition);
    _definitions.insert_or_assign(name.id, definition);
}

void ValueSources::noteValues(syntax::Pattern const& pattern, syntax::Expr const& subject)
{
    auto const& value = withoutParens(subject);
    auto const all = [&](auto const& patterns, auto const& values) {
        if (patterns.size() == values.size())
            for (auto const& [part, each]: std::views::zip(patterns, values))
                noteValues(*part, *each);
    };
    std::visit(Overloaded {
                   [&](syntax::NamePattern const& /*node*/) { _named.insert_or_assign(pattern.id, &value); },
                   [&](syntax::AsPattern const& node) {
                       noteValues(*node.name, value);
                       noteValues(*node.pattern, value);
                   },
                   [&](syntax::TuplePattern const& node) {
                       if (auto const* const tuple = std::get_if<syntax::Tuple>(&value.node))
                           all(node.elements, tuple->elements);
                   },
                   [&](syntax::ListPattern const& node) {
                       if (auto const* const list = std::get_if<syntax::List>(&value.node))
                           all(node.elements, list->elements);
                   },
                   [&](syntax::ConstructorPattern const& node) {
                       auto const* const callee = node.argument ? calleeOf(_file, value) : nullptr;
                       auto const* const made = callee == nullptr ? nullptr : caseOf(_file, *callee);
                       if (made == nullptr || made->name != node.name)
                           return;
                       if (auto const given = givenIn(_file, value); given.size() == 1)
                           noteValues(*node.argument, *given.front());
                   },
                   [](auto const& /*node*/) {},
               },
               pattern.node);
}

void ValueSources::noteParameters(std::span<syntax::Parameter const> parameters)
{
    for (auto const& parameter: parameters)
        syntax::forEachName(*parameter.pattern, [&](syntax::Pattern const& name) {
            if (auto const* const local = _values.localOf(name.id))
                _parameters.insert(nameOf(*local));
        });
}

template <typename Part>
void ValueSources::collect(Part const& part, std::vector<Source>& found)
{
    if constexpr (std::is_same_v<Part, syntax::Pattern>)
    {
        if (std::holds_alternative<syntax::NamePattern>(part.node))
            define(part, false);
    }
    else if constexpr (std::is_same_v<Part, syntax::Expr>)
    {
        if (auto const* const local = _values.localOf(part.id))
            if (auto const known = _locals.find(*local); known != _locals.end())
                _definitions.insert_or_assign(part.id, known->second);
        if (auto const* const lambda = std::get_if<syntax::Lambda>(&part.node))
            noteParameters(lambda->parameters);
        if (auto const* const match = std::get_if<syntax::Match>(&part.node))
            for (auto const& arm: match->arms)
                noteValues(*arm.pattern, *match->subject);
    }
    auto const inside = [&](auto const& child) {
        collect(child, found);
    };
    auto const isFunction = [&](syntax::Binding const& binding) {
        return std::holds_alternative<syntax::NamePattern>(binding.target->node)
               && (!binding.parameters.empty() || _values.isFunction(binding.target->id));
    };
    if constexpr (std::is_same_v<Part, syntax::Stmt>)
    {
        if (auto const* const let = std::get_if<syntax::Let>(&part.node))
        {
            // What is assigned to a `let mut` later is not known at a call.
            auto const isKnown = [&](syntax::Binding const& binding) {
                return let->kind != syntax::LetKind::Mutable && isFunction(binding);
            };
            // Each definition of a `let rec … and` can use the later ones.
            for (auto const& binding: let->bindings)
                if (isKnown(binding))
                    define(*binding.target, true);
            for (auto const& binding: let->bindings)
            {
                if (!isKnown(binding))
                {
                    if (let->kind == syntax::LetKind::Plain || let->kind == syntax::LetKind::Manual)
                        noteValues(*binding.target, *binding.body);
                    syntax::forEachChild(binding, inside);
                    continue;
                }
                noteParameters(binding.parameters);
                for (auto const& parameter: binding.parameters)
                    collect(*parameter.pattern, found);
                collect(*binding.body, found);
                found.push_back({ .name = binding.target->id, .binding = &binding });
            }
            return;
        }
        if (auto const* const property = std::get_if<syntax::PropertyDecl>(&part.node))
            for (auto const& accessor: property->accessors)
            {
                noteParameters(accessor.function.parameters);
                for (auto const& parameter: accessor.function.parameters)
                    collect(*parameter.pattern, found);
                collect(*accessor.function.body, found);
                found.push_back({ .name = accessor.function.target->id, .binding = &accessor.function });
            }
    }
    syntax::forEachChild(part, inside);
}

void ValueSources::examine(std::span<Source const> functions)
{
    auto const isNone =
        Held { .hasNew = false, .isUnsure = false, .isCircle = true, .owner = {}, .locals = {} };
    for (auto const& each: functions)
        _functions.insert_or_assign(
            each.name,
            Function { .given = isNone, .parameters = {}, .storage = { .parameters = {}, .others = {} } });
    for ([[maybe_unused]] auto const round: std::views::iota(0, MaxRounds))
    {
        _held.clear();
        _flows.clear();
        auto isSame = true;
        for (auto const& each: functions)
        {
            auto found = functionOf(*each.binding);
            auto& known = _functions.at(each.name);
            isSame = isSame && known == found;
            known = std::move(found);
        }
        if (isSame)
            return;
    }
    for (auto const& each: functions)
    {
        auto& known = _functions.at(each.name);
        known.given.isUnsure = true;
        known.storage = {};
    }
}

ValueSources::Function ValueSources::functionOf(syntax::Binding const& binding)
{
    auto parameters = patternsOf(binding.parameters);
    auto const* body = &withoutParens(*binding.body);
    if (auto const* const lambda = std::get_if<syntax::Lambda>(&body->node))
    {
        parameters.append_range(patternsOf(lambda->parameters));
        body = lambda->body.get();
    }
    else if (parameters.empty() && _values.isFunction(body->id))
    {
        return functionIn(*body);
    }
    return functionOf(parameters, *body);
}

ValueSources::Function ValueSources::functionOf(std::span<syntax::Pattern const* const> parameters,
                                                syntax::Expr const& body)
{
    auto result =
        Function { .given = heldIn(body), .parameters = {}, .storage = storageOf(parameters, body) };
    for (auto const* const parameter: parameters)
        result.parameters.push_back(withoutPaths(keptBy(*parameter, result.given)));
    if (isUnreachable(body))
    {
        // It has no result, so each one is new. Its type says what to expect of the function that will be
        // there: a value whose type is a variable can only be one that it is given.
        result.given.hasNew = _values.isKnownToHoldKind(body.id);
        result.given.isUnsure = !result.given.hasNew && _values.holdsKind(body.id);
        if (!result.given.hasNew)
            std::ranges::fill(result.parameters, Kept::Unsure);
    }
    for (auto const* const parameter: parameters)
        forget(*parameter, result.given);
    if (givesErrors(body))
    {
        result.given.isUnsure = true;
        std::ranges::fill(result.parameters, Kept::Unsure);
    }
    return result;
}

template <typename Part>
bool ValueSources::givesErrors(Part const& part)
{
    if constexpr (std::is_same_v<Part, syntax::Expr>)
    {
        if (std::holds_alternative<syntax::Lambda>(part.node)
            || std::holds_alternative<syntax::PlaceholderLambda>(part.node))
            return false; // A `?` in it leaves only that.
        if (auto const* const exit = std::get_if<syntax::Unary>(&part.node);
            exit != nullptr && exit->op == syntax::UnaryOp::Propagate)
            if (auto const* const type = typeOfNode(_file, exit->operand->id))
                if (auto const* const result = std::get_if<typedtree::ResultType>(type);
                    result != nullptr && _values.gives(result->error))
                    return true;
    }
    auto isFound = false;
    syntax::forEachChild(part, [&](auto const& child) { isFound = isFound || givesErrors(child); });
    return isFound;
}

// }}}
// {{{ Values

ValueSources::Held const& ValueSources::heldIn(syntax::Expr const& expr)
{
    if (auto const known = _held.find(expr.id); known != _held.end())
        return known->second;
    // Nobody follows what a function gives that something else holds.
    auto held = Held {};
    if (_values.canHold(expr.id))
        held = find(expr);
    else if (_values.canGive(expr.id))
        held = unknownIn(expr);
    return _held.insert_or_assign(expr.id, std::move(held)).first->second;
}

ValueSources::Held ValueSources::find(syntax::Expr const& expr)
{
    auto const* const target = _values.targetOf(expr.id);
    if (target != nullptr && !_file.members.contains(expr.id))
        return ofName(expr, target);
    if (calleeOf(_file, expr) != nullptr)
        return ofCall(expr);
    auto const unknown = [&] {
        return unknownIn(expr);
    };
    auto const partOf = [&](syntax::Expr const& whole, Kept kept) {
        return named(heldIn(whole), kept);
    };
    return std::visit(
        Overloaded {
            [&](syntax::Name const& /*node*/) { return unknown(); },
            [&](syntax::Placeholder const& /*node*/) {
                auto held = Held {};
                held.locals.emplace(nameOf(expr), Held::Local { .kept = Kept::Once, .text = "_" });
                return held;
            },
            [&](syntax::Field const& node) {
                return partOf(*node.base, isOnlyPart(node) ? Kept::Once : Kept::Unsure);
            },
            [&](syntax::Index const& node) { return partOf(*node.base, Kept::Unsure); },
            [&](syntax::Paren const& node) { return heldIn(*node.inner); },
            [&](syntax::Tuple const& node) { return all(node.elements); },
            [&](syntax::List const& node) { return all(node.elements); },
            [&](syntax::Record const& node) { return all(node.fields); },
            [&](syntax::Update const& node) {
                return both(partOf(*node.base, Kept::Unsure), all(node.fields));
            },
            [&](syntax::Comprehension const& node) { return ofElements(expr, node); },
            // It gives the same value each time.
            [&](syntax::Lazy const& node) { return heldIn(*node.body); },
            [&](syntax::Unary const& node) {
                return node.op == syntax::UnaryOp::Propagate ? heldIn(*node.operand) : unknown();
            },
            [&](syntax::Binary const& node) {
                switch (node.op)
                {
                    case syntax::BinaryOp::Cons:
                    case syntax::BinaryOp::Append: return both(heldIn(*node.left), heldIn(*node.right));
                    case syntax::BinaryOp::Default: return either(heldIn(*node.left), heldIn(*node.right));
                    default: return unknown();
                }
            },
            [&](syntax::If const& node) {
                auto held = heldIn(*node.branches.front().body);
                for (auto const& branch: node.branches | std::views::drop(1))
                    held = either(std::move(held), heldIn(*branch.body));
                return node.otherwise ? either(std::move(held), heldIn(*node.otherwise)) : held;
            },
            [&](syntax::Match const& node) { return ofMatch(node); },
            [&](syntax::TryWith const& node) {
                auto held = heldIn(*node.body);
                for (auto const& arm: node.arms)
                {
                    // What an arm takes can come from anywhere in the body.
                    auto given = heldIn(*arm.body);
                    auto const kept = keptBy(*arm.pattern, given);
                    forget(*arm.pattern, given);
                    given.isUnsure = given.isUnsure || isThere(kept);
                    held = either(std::move(held), given);
                }
                return held;
            },
            [&](syntax::TryFinally const& node) { return heldIn(*node.body); },
            [&](syntax::LetIn const& node) {
                return ofBlock(expr, std::span { &node.definition, 1 }, node.body.get());
            },
            [&](syntax::Block const& node) { return ofBlock(expr, node.statements, nullptr); },
            [](syntax::Unreachable const& /*node*/) { return Held {}; },
            [&](auto const& /*node*/) { return unknown(); },
        },
        expr.node);
}

template <typename Part>
ValueSources::Held ValueSources::unknownIn(Part const& part)
{
    auto held = Held { .hasNew = false, .isUnsure = true, .isCircle = false, .owner = {}, .locals = {} };
    if constexpr (std::is_same_v<Part, syntax::Expr>)
        if (auto const* const local = _values.localOf(part.id))
            if (auto const known = _definitions.find(part.id);
                known != _definitions.end() && (_values.canGive(part.id) || _values.isFunction(part.id)))
                held.locals.emplace(nameOf(*local),
                                    Held::Local { .kept = Kept::Unsure, .text = known->second.text });
    syntax::forEachChild(part, [&](auto const& child) { held = both(std::move(held), unknownIn(child)); });
    return held;
}

ValueSources::Held ValueSources::ofName(syntax::Expr const& name, Target const* target)
{
    auto held = Held {};
    if (std::holds_alternative<CaseRef>(*target))
        return held;
    if (auto const* const local = std::get_if<LocalRef>(target))
    {
        auto const known = _definitions.find(name.id);
        auto const text = known == _definitions.end() ? std::string_view { "_" } : known->second.text;
        if (known != _definitions.end() && known->second.value != nullptr)
        {
            // Another name for one value is as good as the first one.
            auto const& value = heldIn(*known->second.value);
            auto const isOther = !value.hasNew && !value.isUnsure && !value.isCircle && value.owner.empty()
                                 && value.locals.size() == 1;
            if (isOther && value.locals.begin()->second.kept == Kept::Once
                && !value.locals.begin()->second.isFunction)
                return value;
        }
        held.locals.emplace(nameOf(local->local), Held::Local { .kept = Kept::Once, .text = text });
        return held;
    }
    if (_values.isPropertyRead(*target))
        return namedFunction(name).given;
    if (auto const* const own = std::get_if<TopLevelRef>(target))
        held.owner = _file.resolved.bindings.at(std::to_underlying(own->binding)).name;
    else if (auto const* const import = std::get_if<ImportRef>(target))
        held.owner = writtenName(import->name);
    else
        held.isUnsure = true;
    return held;
}

ValueSources::Held ValueSources::ofMatch(syntax::Match const& match)
{
    // `match (a, b) with` only looks at both, so each of them can be followed on its own.
    auto const& subject = withoutParens(*match.subject);
    auto const* const tuple = std::get_if<syntax::Tuple>(&subject.node);
    auto parts = std::vector<syntax::Expr const*> { &subject };
    if (tuple != nullptr)
        parts = tuple->elements | std::views::transform(&syntax::ExprPtr::get)
                | std::ranges::to<std::vector<syntax::Expr const*>>();
    auto kept = std::vector<Kept>(parts.size(), Kept::Nothing);
    // Whether something else can have what an arm gives, because of its body, its guard or one in front of
    // it.
    auto canBeStored = std::vector<bool>(parts.size(), false);
    auto isInGuard = std::vector<bool>(parts.size(), false);
    auto result = std::optional<Held> {};
    for (auto const& arm: match.arms)
    {
        auto given = heldIn(*arm.body);
        auto const* const patterns = std::get_if<syntax::TuplePattern>(&arm.pattern->node);
        for (auto const& [index, each]: std::views::zip(std::views::iota(std::size_t { 0 }), kept))
        {
            auto const isSplit = tuple != nullptr && patterns != nullptr && index < patterns->elements.size();
            auto const& pattern = isSplit ? *patterns->elements[index] : *arm.pattern;
            auto const inArm = keptBy(pattern, given);
            each = eitherOf(each, inArm);
            if (!heldIn(*parts[index]).hasNew)
                continue;
            isInGuard[index] =
                isInGuard[index] || (arm.guard && staysAfter(*arm.guard, pattern) != Stays::Never);
            canBeStored[index] =
                canBeStored[index]
                || (isThere(inArm) && (isInGuard[index] || staysAfter(*arm.body, pattern) != Stays::Never));
        }
        forget(*arm.pattern, given);
        result = result ? either(std::move(*result), given) : std::move(given);
    }
    auto held = result.value_or(Held {});
    for (auto const& [part, often, isStored]: std::views::zip(parts, kept, canBeStored))
        held = both(std::move(held), unsureIf(named(heldIn(*part), often), isStored));
    return held;
}

ValueSources::Held ValueSources::ofBlock(syntax::Expr const& whole,
                                         std::span<syntax::StmtPtr const> statements,
                                         syntax::Expr const* last)
{
    if (last == nullptr && !statements.empty())
        if (auto const* const value = std::get_if<syntax::ExprStmt>(&statements.back()->node))
        {
            last = value->expr.get();
            statements = statements.first(statements.size() - 1);
        }
    if (last == nullptr)
        return {};
    auto held = heldIn(*last);
    for (auto const& statement: statements | std::views::reverse)
    {
        auto const* const let = std::get_if<syntax::Let>(&statement->node);
        // The block finishes the value of a `let use`, so that name keeps it.
        if (let == nullptr || let->kind == syntax::LetKind::Use)
            continue;
        for (auto const& binding: let->bindings | std::views::reverse)
        {
            auto const isFunction = !binding.parameters.empty() || _values.isFunction(binding.target->id);
            auto const kept = keptBy(*binding.target, held);
            forget(*binding.target, held);
            // It can have got its value anywhere in the block.
            if (let->kind == syntax::LetKind::Mutable && isThere(kept))
            {
                for (auto const& each: statements)
                    held = both(std::move(held), unknownIn(*each));
            }
            else if (!isFunction)
            {
                auto value = named(heldIn(*binding.body), kept);
                auto const canBeStored = value.hasNew && staysAfter(whole, *binding.target) != Stays::Never;
                held = both(std::move(held), unsureIf(std::move(value), canBeStored));
            }
            else if (isThere(kept))
            {
                // Something holds the function, which can be called there.
                held = both(std::move(held), unknownIn(*binding.body));
            }
        }
    }
    return held;
}

ValueSources::Held ValueSources::ofElements(syntax::Expr const& whole, syntax::Comprehension const& list)
{
    auto held = heldIn(*list.body);
    auto sources = std::vector<Held> {};
    auto isRepeated = false;
    for (auto const& generator: list.generators | std::views::reverse)
    {
        auto kept = keptBy(*generator.pattern, held);
        // What a guard leaves out is lost, and what stands in front of another source is there for each of
        // its elements.
        if ((generator.guard || isRepeated) && isThere(kept))
            kept = Kept::Unsure;
        auto source = named(heldIn(*generator.source), kept);
        auto const canBeStored = source.hasNew && staysAfter(whole, *generator.pattern) != Stays::Never;
        sources.push_back(unsureIf(std::move(source), canBeStored));
        isRepeated = true;
    }
    for (auto const& generator: list.generators)
        forget(*generator.pattern, held);
    // Each round makes its own new values, but gives the others once more.
    for (auto& local: held.locals | std::views::values)
        local.kept = within(Kept::Unsure, local.kept);
    for (auto const& source: sources)
        held = both(std::move(held), source);
    return held;
}

ValueSources::Held ValueSources::all(std::span<syntax::ExprPtr const> parts)
{
    return std::ranges::fold_left(
        parts, Held {}, [&](Held held, auto const& part) { return both(std::move(held), heldIn(*part)); });
}

ValueSources::Held ValueSources::all(std::span<syntax::FieldInit const> fields)
{
    return std::ranges::fold_left(fields, Held {}, [&](Held held, auto const& field) {
        return both(std::move(held), heldIn(*field.value));
    });
}

bool ValueSources::isOnlyPart(syntax::Field const& field)
{
    auto const* const type = typeOfNode(_file, field.base->id);
    if (type == nullptr)
        return false;
    if (std::holds_alternative<typedtree::RefType>(*type))
        return true;
    if (auto const* const tuple = std::get_if<typedtree::TupleType>(type))
        return std::ranges::count_if(tuple->elements, [&](auto element) { return _values.holds(element); })
               == 1;
    return std::holds_alternative<typedtree::NamedType>(*type)
           && _values.isOnlyField(field.base->id, field.name);
}

// }}}
// {{{ Calls

ValueSources::Application ValueSources::applicationOf(syntax::Expr const& call) const
{
    auto result = Application {};
    auto taken = std::set<std::size_t> {};
    // The arguments nearest to the function are its first ones.
    auto groups = std::vector<std::vector<syntax::Expr const*>> {};
    auto const* source = &call;
    while (result.function == nullptr)
    {
        if (auto const member = _file.members.find(source->id); member != _file.members.end())
        {
            auto const receiver = std::size_t { member->second.receiver };
            taken.insert(receiver);
            result.arguments.push_back(
                { .parameter = receiver, .value = std::get<syntax::Field>(source->node).base.get() });
            result.function = source;
        }
        else if (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
        {
            source = paren->inner.get();
        }
        else if (auto const* const node = std::get_if<syntax::Call>(&source->node))
        {
            groups.push_back(node->arguments | std::views::transform(&syntax::ExprPtr::get)
                             | std::ranges::to<std::vector<syntax::Expr const*>>());
            source = node->callee.get();
        }
        else if (auto const* const pipe = std::get_if<syntax::Binary>(&source->node);
                 pipe != nullptr && pipe->op == syntax::BinaryOp::Pipe)
        {
            groups.push_back({ pipe->left.get() });
            source = pipe->right.get();
        }
        else
        {
            result.function = source;
        }
    }
    auto next = std::size_t { 0 };
    for (auto const* const argument: groups | std::views::reverse | std::views::join)
    {
        while (taken.contains(next))
            ++next;
        result.arguments.push_back({ .parameter = next++, .value = argument });
    }
    return result;
}

ValueSources::Held ValueSources::ofCall(syntax::Expr const& call)
{
    auto const* const callee = calleeOf(_file, call);
    if (callee != nullptr && caseOf(_file, *callee) != nullptr)
        return std::ranges::fold_left(
            applicationOf(call).arguments, Held {}, [&](Held held, Argument const& argument) {
                return both(std::move(held), heldIn(*argument.value));
            });
    return apply(applicationOf(call)).given;
}

ValueSources::Function ValueSources::namedFunction(syntax::Expr const& name)
{
    auto const fromOutside = [](ResultSources const& sources) {
        return Function {
            .given = { .hasNew = sources.hasNew,
                       .isUnsure = sources.isUnsure,
                       .isCircle = false,
                       .owner = sources.owner,
                       .locals = {} },
            .parameters = sources.parameters,
            .storage = { .parameters = sources.stored | std::views::transform([](StoredArgument argument) {
                                           return StoredParameter { .argument = argument, .lentTo = {} };
                                       })
                                       | std::ranges::to<std::vector>() }
        };
    };
    auto const ofFile = [&](syntax::NodeId node) {
        auto const known = _functions.find(node);
        return known == _functions.end() ? fromOutside({}) : known->second;
    };
    auto const member = _file.members.find(name.id);
    auto const* const target =
        member == _file.members.end() ? _values.targetOf(name.id) : &member->second.function;
    if (target == nullptr)
        return fromOutside({});
    if (isExit(*target))
        return {};
    return std::visit(
        Overloaded {
            [&](LocalRef const& local) {
                auto const known = _definitions.find(name.id);
                if (known != _definitions.end() && known->second.function)
                    return ofFile(*known->second.function);
                // Whoever gives this function knows more.
                auto result = Function {};
                auto const text = known == _definitions.end() ? std::string_view {} : known->second.text;
                result.given.locals.emplace(
                    nameOf(local.local),
                    Held::Local { .kept = Kept::Once, .text = text, .isFunction = true });
                result.storage.others = { .isSure = false, .lentTo = { nameOf(local.local) } };
                return result;
            },
            [&](TopLevelRef const& own) {
                return ofFile(_file.resolved.bindings.at(std::to_underlying(own.binding)).node);
            },
            [&](ImportRef const& import) {
                auto const* const value = _values.valueOf(import);
                return fromOutside(value == nullptr ? ResultSources {} : value->sources);
            },
            [&](BuiltinRef const& builtin) {
                if (handsOut(builtin))
                    return Function { .given = {},
                                      .parameters = { Kept::Once },
                                      .storage = { .parameters = { StoredParameter {} } } };
                auto const* const known = _values.catalogue().findFunction(builtin.name);
                return fromOutside(known == nullptr ? ResultSources {} : known->sources);
            },
            // A case holds all that it is given.
            [&](CaseRef const& /*made*/) {
                auto result = Function {};
                auto const* type = typeOfNode(_file, name.id);
                while (type != nullptr && std::holds_alternative<typedtree::FunctionType>(*type))
                {
                    result.parameters.push_back(Kept::Once);
                    result.storage.parameters.emplace_back();
                    type = &_file.types[std::get<typedtree::FunctionType>(*type).result];
                }
                return result;
            },
            [&](auto const& /*other*/) { return fromOutside({}); },
        },
        *target);
}

ValueSources::Function ValueSources::rootFunction(syntax::Expr const& function)
{
    return _file.members.contains(function.id) ? namedFunction(function) : functionIn(function);
}

ValueSources::Function ValueSources::functionIn(syntax::Expr const& expr)
{
    auto const& function = withoutParens(expr);
    if (_values.targetOf(function.id) != nullptr)
        return namedFunction(function);
    if (calleeOf(_file, function) != nullptr)
        return apply(applicationOf(function));
    if (auto const* const lambda = std::get_if<syntax::Lambda>(&function.node))
        return functionOf(patternsOf(lambda->parameters), *lambda->body);
    if (auto const* const lambda = std::get_if<syntax::PlaceholderLambda>(&function.node))
    {
        auto placeholders = std::vector<syntax::Expr const*> {};
        addPlaceholders(*lambda->body, placeholders);
        auto result = functionOf({}, *lambda->body);
        auto numbers = std::map<Name, std::size_t> {};
        for (auto const& [number, each]: std::views::zip(std::views::iota(std::size_t { 0 }), placeholders))
            numbers.emplace(nameOf(*each), number);
        result.storage = storageOf(numbers, placeholders.size(), *lambda->body);
        for (auto const* const each: placeholders)
        {
            auto const known = result.given.locals.extract(nameOf(*each));
            result.parameters.push_back(known.empty() ? Kept::Never : withoutPaths(known.mapped().kept));
        }
        return result;
    }
    auto const* const both = std::get_if<syntax::Binary>(&function.node);
    auto const isForward = both != nullptr && both->op == syntax::BinaryOp::ComposeForward;
    if (isForward || (both != nullptr && both->op == syntax::BinaryOp::ComposeBackward))
    {
        auto first = functionIn(isForward ? *both->left : *both->right);
        auto second = functionIn(isForward ? *both->right : *both->left);
        first.given = unsureIf(std::move(first.given), storedAs(second, 0, {}) != Stored {});
        first.storage = storageOfBoth(std::move(first.storage), second);
        auto kept = second.parameters.empty() ? Kept::Unsure : second.parameters.front();
        if (kept == Kept::ByFunction)
            kept = Kept::Unsure;
        for (auto& each: first.parameters)
            each = within(kept, each);
        first.given = ValueSources::both(std::move(second.given), scaled(std::move(first.given), kept));
        return first;
    }
    auto result = Function { .given = unknownIn(function), .parameters = {} };
    if (auto const* const local = rootLocalOf(_file, function))
        result.storage.others = { .isSure = false, .lentTo = { nameOf(local->local) } };
    return result;
}

bool ValueSources::isInParameter(syntax::Expr const& function) const
{
    auto const* const local = rootLocalOf(_file, function);
    return local != nullptr && _parameters.contains(nameOf(local->local));
}

Kept ValueSources::keptByFunctions(Application const& application)
{
    auto kept = std::optional<Kept> {};
    for (auto const& [parameter, value]: application.arguments)
    {
        if (!_values.isFunction(value->id))
            continue;
        auto const function = functionIn(*value);
        auto const isParameter = std::ranges::any_of(function.given.locals | std::views::values,
                                                     [](auto const& local) { return local.isFunction; });
        auto each = isParameter ? Kept::ByFunction : Kept::Unsure;
        if (!function.parameters.empty())
            each = *std::ranges::fold_left_first(function.parameters, togetherOf);
        kept = kept ? togetherOf(*kept, each) : each;
    }
    return kept.value_or(Kept::Unsure);
}

Kept ValueSources::keptAs(Function const& function, Argument const& argument, Kept byFunctions) const
{
    auto const isFunctionOfCaller =
        function.parameters.empty()
        && std::ranges::any_of(function.given.locals | std::views::values,
                               [](auto const& local) { return local.isFunction; });
    if (isFunctionOfCaller)
        return Kept::ByFunction;
    if (argument.parameter >= function.parameters.size())
        return function.given.isCircle ? Kept::Nothing : Kept::Unsure;
    auto const kept = function.parameters[argument.parameter];
    return kept == Kept::ByFunction ? byFunctions : withoutPaths(kept);
}

ValueSources::Function ValueSources::apply(Application const& application)
{
    auto const function = rootFunction(*application.function);
    auto const byFunctions = keptByFunctions(application);
    auto const isOfCaller = isInParameter(*application.function);
    auto given = function.given;
    auto left = std::vector<Kept> {};
    for (auto const& [index, kept]: std::views::zip(std::views::iota(std::size_t { 0 }), function.parameters))
        if (!std::ranges::contains(application.arguments, index, &Argument::parameter))
            left.push_back(kept);
    for (auto const& argument: application.arguments)
    {
        auto const kept = keptAs(function, argument, byFunctions);
        // The function can put a new value somewhere, and still give it.
        auto const isStored = [&](Held const& held) {
            return held.hasNew && storedAs(function, argument.parameter, application.arguments) != Stored {};
        };
        // The function that the call gives gets an argument, too, and nobody has looked at that one.
        if (kept == Kept::Unsure && argument.parameter >= function.parameters.size())
            given.isUnsure = true;
        if (!_values.isFunction(argument.value->id))
        {
            auto held = scaled(heldIn(*argument.value), kept);
            if (kept == Kept::ByFunction || isOfCaller)
                for (auto& local: held.locals | std::views::values)
                    local.isByCaller = true;
            auto const canBeStored = isStored(held);
            given = both(std::move(given), unsureIf(std::move(held), canBeStored));
            continue;
        }
        if (!isThere(kept))
            continue;
        // Each call makes its own new values, but gives the others once more.
        auto results = functionIn(*argument.value).given;
        for (auto& local: results.locals | std::views::values)
            local.kept = within(Kept::Unsure, local.kept);
        auto const canBeStored = isStored(results);
        given = both(std::move(given), unsureIf(std::move(results), canBeStored));
    }
    return { .given = std::move(given),
             .parameters = std::move(left),
             .storage = storageOfRest(function, application.arguments) };
}

// }}}
// {{{ Sets of values

Kept ValueSources::keptBy(syntax::Pattern const& pattern, Held const& held)
{
    if (auto const* const choice = std::get_if<syntax::OrPattern>(&pattern.node))
        return std::ranges::fold_left(choice->alternatives, Kept::Nothing, [&](Kept kept, auto const& each) {
            return eitherOf(kept, keptBy(*each, held));
        });
    if (auto const* const whole = std::get_if<syntax::AsPattern>(&pattern.node))
        return bothOf(keptBy(*whole->name, held), keptBy(*whole->pattern, held));
    if (std::holds_alternative<syntax::NamePattern>(pattern.node))
    {
        auto const* const local = _values.localOf(pattern.id);
        if (local == nullptr)
            return Kept::Nothing; // It is a case, or has an error.
        if (auto const known = held.locals.find(nameOf(*local)); known != held.locals.end())
            return known->second.kept;
        return _values.canGive(pattern.id) || _values.isFunction(pattern.id) ? Kept::Never : Kept::Nothing;
    }
    if (std::holds_alternative<syntax::WildcardPattern>(pattern.node))
        return _values.canGive(pattern.id) ? Kept::Never : Kept::Nothing;
    auto kept = Kept::Nothing;
    syntax::forEachChild(pattern, [&](auto const& child) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
            kept = togetherOf(kept, keptBy(child, held));
    });
    return kept;
}

void ValueSources::forget(syntax::Pattern const& pattern, Held& held) const
{
    syntax::forEachName(pattern, [&](syntax::Pattern const& name) {
        if (auto const* const local = _values.localOf(name.id))
            held.locals.erase(nameOf(*local));
    });
}

ValueSources::Held ValueSources::scaled(Held held, Kept kept)
{
    if (kept == Kept::Once)
        return held;
    for (auto& local: held.locals | std::views::values)
        local.kept = within(kept, local.kept);
    if (kept == Kept::Nothing || kept == Kept::Never)
        return { .hasNew = false,
                 .isUnsure = false,
                 .isCircle = false,
                 .owner = {},
                 .locals = kept == Kept::Nothing ? std::move(held.locals) : std::map<Name, Held::Local> {} };
    if (kept != Kept::Partly && std::exchange(held.hasNew, false))
        held.isUnsure = true;
    return held;
}

ValueSources::Held ValueSources::unsureIf(Held held, bool canBeStored)
{
    held.isUnsure = held.isUnsure || (canBeStored && held.hasNew);
    return held;
}

ValueSources::Held ValueSources::named(Held held, Kept kept)
{
    for (auto& local: held.locals | std::views::values)
        local.kept = withoutPaths(local.kept);
    return scaled(std::move(held), kept);
}

bool ValueSources::isByCallerInBoth(Held::Local const& left, Held::Local const& right)
{
    return (left.isByCaller || !isThere(left.kept)) && (right.isByCaller || !isThere(right.kept));
}

ValueSources::Held ValueSources::either(Held left, Held const& right)
{
    for (auto& [name, local]: left.locals)
        if (!right.locals.contains(name))
            local.kept = eitherOf(local.kept, Kept::Never);
    for (auto const& [name, local]: right.locals)
    {
        auto const [place, isNew] = left.locals.emplace(name, local);
        auto& known = place->second;
        known.isByCaller = isByCallerInBoth(known, local);
        known.kept = eitherOf(isNew ? Kept::Never : known.kept, local.kept);
    }
    left.hasNew = left.hasNew || right.hasNew;
    left.isUnsure = left.isUnsure || right.isUnsure;
    left.isCircle = left.isCircle && right.isCircle;
    if (left.owner.empty())
        left.owner = right.owner;
    return left;
}

ValueSources::Held ValueSources::both(Held left, Held const& right)
{
    for (auto const& [name, local]: right.locals)
        if (auto const [place, isNew] = left.locals.emplace(name, local); !isNew)
        {
            place->second.isByCaller = isByCallerInBoth(place->second, local);
            place->second.kept = bothOf(place->second.kept, local.kept);
        }
    left.hasNew = left.hasNew || right.hasNew;
    left.isUnsure = left.isUnsure || right.isUnsure;
    left.isCircle = left.isCircle || right.isCircle;
    if (left.owner.empty())
        left.owner = right.owner;
    return left;
}

// }}}

} // namespace endo::frontend
