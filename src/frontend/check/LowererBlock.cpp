// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <functional>
#include <iterator>
#include <ranges>
#include <set>
#include <type_traits>

#include <frontend/check/KeptValues.hpp>
#include <frontend/check/Lowerer.hpp>
#include <frontend/syntax/LostNames.hpp>

/// Statements and definitions inside functions.
namespace endo::frontend
{

namespace
{
    /// A `let` that takes a value apart needs one `match` for each name, so their number has a limit.
    constexpr auto MaxPartNames = std::size_t { 64 };

    /// How large a tree with copies of generic functions can be, compared with the source.
    constexpr auto MaxGrowth = std::size_t { 64 };
    constexpr auto AlwaysAllowed = std::size_t { 10'000 };

    /// The operators whose value has the operands in it, or is one of them.
    constexpr auto PassingOperators =
        std::array { syntax::BinaryOp::Default, syntax::BinaryOp::Cons, syntax::BinaryOp::Append };

    template <typename... Visitors>
    struct Overloaded: Visitors...
    {
        using Visitors::operator()...;
    };

    /// @return Where a definition that is a function starts: at its first parameter.
    [[nodiscard]] SourceRange functionRange(syntax::Binding const& binding)
    {
        auto range = binding.body->range;
        if (!binding.parameters.empty())
        {
            range.line = binding.parameters.front().range.line;
            range.column = binding.parameters.front().range.column;
        }
        return range;
    }
} // namespace

// {{{ Blocks

ExprId Lowerer::block(std::span<syntax::StmtPtr const> statements,
                      syntax::Expr const* last,
                      SourceRange range,
                      TypeId type,
                      Position position,
                      std::vector<typedtree::LocalCleanup> cleanup)
{
    // What leaves nothing does not count as the end of the block: the call in front of it is the last thing
    // that the block does.
    auto const isEndHidden = last == nullptr && !statements.empty() && leavesNothing(*statements.back());
    while (last == nullptr && !statements.empty() && leavesNothing(*statements.back()))
    {
        if (auto const* const let = std::get_if<syntax::Let>(&statements.back()->node))
            for (auto const& binding: let->bindings)
                leaveOut(allClausesIn(binding));
        statements = statements.first(statements.size() - 1);
    }
    if (last == nullptr && !statements.empty())
        if (auto const* const expr = std::get_if<syntax::ExprStmt>(&statements.back()->node);
            expr != nullptr && (!isEndHidden || typeOf(*expr->expr) == _unit))
        {
            last = expr->expr.get();
            statements = statements.first(statements.size() - 1);
        }

    // A call is no tail call if something is closed after it.
    auto const isUse = [](syntax::StmtPtr const& statement) {
        auto const* const let = std::get_if<syntax::Let>(&statement->node);
        return let != nullptr && let->kind == syntax::LetKind::Use;
    };
    if (!cleanup.empty() || std::ranges::any_of(statements, isUse))
        position = Position::Inner;
    auto open = OpenBlock { .statements = {}, .groups = {}, .cleanup = std::move(cleanup) };
    for (auto const& statement: statements)
    {
        open.statements.emplace_back();
        std::visit([&](auto const& node) { local(*statement, node, open); }, statement->node);
    }
    auto const value = last == nullptr ? std::optional<ExprId> {} : lower(*last, position);

    // From the last one on, since what is needed of a definition is known when all that stands behind it is
    // lowered, copies of other definitions included.
    for (auto& group: open.groups | std::views::reverse)
        open.statements[group.place] = copiesOf(group);

    auto all = std::vector<ExprId> {};
    for (auto const& each: open.statements)
        std::ranges::copy(each, std::back_inserter(all));
    if (value)
        all.push_back(*value);
    auto const isDefinition = [&](ExprId id) {
        auto const& kind = _tree.expr(id).kind;
        return std::holds_alternative<typedtree::LetExpr>(kind)
               || std::holds_alternative<typedtree::LetRecExpr>(kind);
    };
    if (all.empty() || isDefinition(all.back()))
        all.push_back(unitAt(range));
    if (all.size() == 1 && open.cleanup.empty())
        return all.front();
    return add(typedtree::BlockExpr { std::move(open.cleanup) }, type, range, std::move(all));
}

ExprId Lowerer::closing(syntax::Expr const& expr,
                        std::vector<typedtree::LocalCleanup> cleanup,
                        Position position)
{
    if (cleanup.empty())
        return lower(expr, position);
    auto const* const statements = std::get_if<syntax::Block>(&expr.node);
    return statements == nullptr
               ? block({}, &expr, expr.range, typeOf(expr), position, std::move(cleanup))
               : block(
                     statements->statements, nullptr, expr.range, typeOf(expr), position, std::move(cleanup));
}

std::vector<typedtree::LocalCleanup> Lowerer::cleanupOf(syntax::Pattern const& pattern,
                                                        syntax::Expr const& subject)
{
    auto found = Closables {};
    addClosables(pattern, subject, found);
    // The copies of a generic function have the same patterns.
    if (found.mixed && _mixedPatterns.insert(pattern.id).second)
        _diagnostics.error(
            pattern.range,
            std::format("one alternative takes '{}' from '{}', which keeps it, and another one "
                        "takes a new value that is closed here",
                        std::get<syntax::NamePattern>(found.mixed->name->node).name,
                        rootName(*found.mixed->owner)),
            "write an arm for each of them");
    // The tree wants the order in which it binds them; there, `as` comes first.
    std::ranges::sort(found.cleanup, {}, &typedtree::LocalCleanup::local);
    return std::move(found.cleanup);
}

bool Lowerer::leavesNothing(syntax::Stmt const& last) const
{
    if (std::holds_alternative<syntax::Assert>(last.node)
        || std::holds_alternative<syntax::Assume>(last.node))
        return true;
    auto const* const let = std::get_if<syntax::Let>(&last.node);
    if (let == nullptr)
        return false;
    auto const all = std::span { let->bindings };
    if (let->recursion == syntax::Recursion::Recursive)
        return !variablesOf(all).empty();
    return std::ranges::all_of(std::views::iota(std::size_t { 0 }, all.size()), [&](std::size_t index) {
        return !variablesOf(all.subspan(index, 1)).empty();
    });
}

void Lowerer::addClosables(syntax::Pattern const& pattern, syntax::Expr const& subject, Closables& found)
{
    if (auto const* const paren = std::get_if<syntax::Paren>(&subject.node))
    {
        addClosables(pattern, *paren->inner, found);
        return;
    }
    auto const isName = std::holds_alternative<syntax::NamePattern>(pattern.node)
                        || std::holds_alternative<syntax::AsPattern>(pattern.node);
    auto const close = isName ? _uses.closingFunctionOf(typeOf(pattern.id)) : std::nullopt;
    if (!close)
    {
        // `match (a, b) with` only looks at both; each has an owner of its own.
        auto const* const parts = std::get_if<syntax::TuplePattern>(&pattern.node);
        auto const* const values = std::get_if<syntax::Tuple>(&subject.node);
        if (parts != nullptr && values != nullptr)
        {
            for (auto const& [part, value]: std::views::zip(parts->elements, values->elements))
                addClosables(*part, *value, found);
            return;
        }
        syntax::forEachChild(pattern, [&](auto const& child) {
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
                addClosables(child, subject, found);
        });
        return;
    }
    // All names in it are names of this one value. Another alternative may have listed one of them.
    auto const* const owner = ownerOf(subject);
    auto locals = std::vector<LocalId> {};
    for (auto const* const name: namesOf(pattern))
    {
        auto const local = _body.names.at(std::get<LocalRef>(*targetOf(name->id)).local);
        locals.push_back(local);
        auto const* const known = found.owners.emplace(local, owner).first->second;
        if (!found.mixed && (known == nullptr) != (owner == nullptr))
            found.mixed = { .name = name, .owner = owner == nullptr ? known : owner };
    }
    auto const isListed = std::ranges::any_of(
        found.cleanup, [&](auto const& each) { return std::ranges::contains(locals, each.local); });
    if (owner == nullptr && !isListed)
        found.cleanup.push_back({ .local = locals.front(), .close = *close });
}

syntax::Expr const& Lowerer::rootOf(syntax::Expr const& kept) const
{
    auto const* source = &kept;
    while (true)
    {
        auto const* const paren = std::get_if<syntax::Paren>(&source->node);
        auto const* const index = std::get_if<syntax::Index>(&source->node);
        auto const* const field = std::get_if<syntax::Field>(&source->node);
        if (paren != nullptr)
            source = paren->inner.get();
        else if (index != nullptr)
            source = index->base.get();
        else if (field != nullptr && targetOf(source->id) == nullptr)
            source = field->base.get();
        else // `M.x` is a name too.
            return *source;
    }
}

std::string_view Lowerer::rootName(syntax::Expr const& kept) const
{
    auto const& root = rootOf(kept);
    if (auto const* const field = std::get_if<syntax::Field>(&root.node))
        return field->name;
    auto const* const name = std::get_if<syntax::Name>(&root.node);
    return name == nullptr ? std::string_view { "_" } : std::string_view { name->name };
}

bool Lowerer::canHoldClosable(TypeId type)
{
    if (auto const known = _canHoldClosable.find(type); known != _canHoldClosable.end())
        return known->second;

    // Where a type was found. The variables of a declaration stand for the arguments, which are looked at
    // where the type is used.
    enum class Place : uint8_t
    {
        Use,
        Declaration,
    };
    auto const search = [&] {
        auto seen = std::set<std::pair<TypeId, Place>> {};
        auto left = std::vector { std::pair { type, Place::Use } };
        while (!left.empty())
        {
            auto const [next, place] = left.back();
            left.pop_back();
            if (!seen.emplace(next, place).second)
                continue;
            auto const& kind = _tree.types()[next];
            if (std::holds_alternative<typedtree::TypeVariable>(kind) && place == Place::Use)
                return true;
            if (std::holds_alternative<typedtree::FunctionType>(kind))
                continue; // No pattern takes anything out of a function.
            for (auto const part: typedtree::partsOf(kind))
                left.emplace_back(part, place);
            auto const* const named = std::get_if<typedtree::NamedType>(&kind);
            if (named == nullptr)
                continue;
            auto const* const declaration = _tree.findTypeDecl(named->module, named->name);
            if (declaration == nullptr || declaration->closedBy)
                return true;
            auto const add = [&](std::vector<typedtree::Field> const& fields) {
                for (auto const& field: fields)
                    left.emplace_back(field.type, Place::Declaration);
            };
            if (auto const* const record = std::get_if<typedtree::RecordDecl>(&declaration->definition))
                add(record->fields);
            else if (auto const* const choice = std::get_if<typedtree::UnionDecl>(&declaration->definition))
                for (auto const& each: choice->cases)
                    add(each.fields);
        }
        return false;
    };
    return _canHoldClosable.emplace(type, search()).first->second;
}

syntax::Expr const* Lowerer::ownerOf(syntax::Expr const& expr)
{
    // `None` is a name too, but not that of a value which something else closes.
    auto const* const target = targetOf(expr.id);
    if ((target != nullptr && std::holds_alternative<CaseRef>(*target)) || !canHoldClosable(typeOf(expr)))
        return nullptr;
    auto const isPropertyRead = [&](Target const& name) {
        return isProperty(name, syntax::AccessorKind::Get);
    };
    if (isKept(_file, expr, isPropertyRead))
    {
        auto const* const root = targetOf(rootOf(expr).id);
        auto const* const local = root == nullptr ? nullptr : std::get_if<LocalRef>(root);
        return local != nullptr && _newElements.contains(local->local) ? nullptr : &expr;
    }
    for (auto const* const value: valuesIn(expr))
        if (auto const* const owner = ownerOf(*value))
            return owner;

    auto const* const comprehension = std::get_if<syntax::Comprehension>(&expr.node);
    if (comprehension == nullptr)
        return nullptr;
    // What it runs over is new, and so are the elements that its body names.
    auto outside = _newElements;
    for (auto const& generator: comprehension->generators)
        for (auto const* const name: namesOf(*generator.pattern))
            if (auto const* const element = std::get_if<LocalRef>(targetOf(name->id)))
                _newElements.insert(element->local);
    auto const* const owner = ownerOf(*comprehension->body);
    _newElements = std::move(outside);
    return owner;
}

std::vector<syntax::Expr const*> Lowerer::argumentsOf(syntax::Expr const& call) const
{
    auto arguments = std::vector<syntax::Expr const*> {};
    // The calls and functions that are left. A function can have some of its arguments already.
    auto left = std::vector { &call };
    auto const add = [&](syntax::Expr const& argument) {
        // It stands for another argument, which is found where it is given.
        if (!std::holds_alternative<syntax::Placeholder>(argument.node))
            arguments.push_back(&argument);
    };
    while (!left.empty())
    {
        auto const& next = *left.back();
        left.pop_back();
        std::visit(Overloaded {
                       [&](syntax::Paren const& node) { left.push_back(node.inner.get()); },
                       [&](syntax::PlaceholderLambda const& node) { left.push_back(node.body.get()); },
                       [&](syntax::Call const& node) {
                           left.push_back(node.callee.get());
                           for (auto const& argument: node.arguments)
                               add(*argument);
                       },
                       [&](syntax::Field const& node) {
                           if (_file.members.contains(next.id))
                               add(*node.base);
                       },
                       [&](syntax::Binary const& node) {
                           if (node.op == syntax::BinaryOp::Pipe)
                               add(*node.left);
                           else if (node.op == syntax::BinaryOp::ComposeForward
                                    || node.op == syntax::BinaryOp::ComposeBackward)
                               left.push_back(node.left.get());
                           else
                               return;
                           left.push_back(node.right.get());
                       },
                       [](auto const& /*node*/) {},
                   },
                   next.node);
    }
    return arguments;
}

std::vector<syntax::Expr const*> Lowerer::valuesIn(syntax::Expr const& expr) const
{
    using Values = std::vector<syntax::Expr const*>;
    auto const pointersTo = [](std::span<syntax::ExprPtr const> all) {
        return all | std::views::transform(&syntax::ExprPtr::get) | std::ranges::to<Values>();
    };
    auto const add = [](Values values, auto const& rows, auto part) {
        for (auto const& row: rows)
            values.push_back(std::invoke(part, row).get());
        return values;
    };
    return std::visit(
        Overloaded {
            [&](syntax::Paren const& node) { return Values { node.inner.get() }; },
            [&](syntax::Tuple const& node) { return pointersTo(node.elements); },
            [&](syntax::List const& node) { return pointersTo(node.elements); },
            [&](syntax::Comprehension const& node) {
                return add({}, node.generators, &syntax::Generator::source); // See ownerOf() for its body.
            },
            [&](syntax::Record const& node) { return add({}, node.fields, &syntax::FieldInit::value); },
            [&](syntax::Update const& node) {
                return add({ node.base.get() }, node.fields, &syntax::FieldInit::value);
            },
            // What a call gives can be what it was given.
            [&](syntax::Call const& /*node*/) { return argumentsOf(expr); },
            [&](syntax::Lazy const& node) { return Values { node.body.get() }; },
            [&](syntax::Index const& node) { return Values { node.base.get() }; },
            [&](syntax::Field const& node) {
                // A part, or the argument of a function behind the dot; `M.x` has neither.
                return targetOf(expr.id) == nullptr ? Values { node.base.get() } : Values {};
            },
            [&](syntax::Unary const& node) {
                return node.op == syntax::UnaryOp::Propagate ? Values { node.operand.get() } : Values {};
            },
            [&](syntax::Binary const& node) {
                if (node.op == syntax::BinaryOp::Pipe)
                    return argumentsOf(expr);
                return std::ranges::contains(PassingOperators, node.op)
                           ? Values { node.left.get(), node.right.get() }
                           : Values {};
            },
            [&](syntax::If const& node) {
                auto values = add({}, node.branches, &syntax::Branch::body);
                if (node.otherwise)
                    values.push_back(node.otherwise.get());
                return values;
            },
            [&](syntax::Match const& node) { return add({}, node.arms, &syntax::Arm::body); },
            [&](syntax::TryWith const& node) {
                return add({ node.body.get() }, node.arms, &syntax::Arm::body);
            },
            [&](syntax::TryFinally const& node) { return Values { node.body.get() }; },
            [&](syntax::LetIn const& node) { return Values { node.body.get() }; },
            [&](syntax::Block const& node) {
                auto const* const last = node.statements.empty()
                                             ? nullptr
                                             : std::get_if<syntax::ExprStmt>(&node.statements.back()->node);
                return last == nullptr ? Values {} : Values { last->expr.get() };
            },
            [](auto const& /*node*/) { return Values {}; },
        },
        expr.node);
}

void Lowerer::local(syntax::Stmt const& statement, syntax::ExprStmt const& node, OpenBlock& block)
{
    auto const value = lower(*node.expr);
    auto const type = _tree.expr(value).type;
    if (type == _unit)
        block.add(value);
    else
        block.add(add(
            typedtree::LetExpr { .local = newLocal(type), .name = {} }, _unit, statement.range, { value }));
}

// }}}
// {{{ Definitions

void Lowerer::local(syntax::Stmt const& statement, syntax::Let const& let, OpenBlock& block)
{
    auto const all = std::span { let.bindings };
    if (let.recursion == syntax::Recursion::Recursive)
    {
        if (deferGeneric(all, statement.range, let.recursion, block))
            return;
        auto locals = std::vector<LocalId> {};
        for (auto const& binding: all)
            locals.push_back(bindDefinition(binding, false));
        block.add(letRec(all, locals, statement.range));
        return;
    }
    for (auto const index: std::views::iota(std::size_t { 0 }, all.size()))
    {
        // Each has a place of its own, for the copies.
        if (index > 0)
            block.statements.emplace_back();
        auto const range = all.size() == 1 ? statement.range : all[index].range;
        if (!deferGeneric(all.subspan(index, 1), range, let.recursion, block))
        {
            auto const local = letValue(let, all[index], range, block);
            if (let.kind != syntax::LetKind::Use)
                continue;
            if (auto const close = _uses.closingFunctionOf(_body.locals.at(std::to_underlying(local)).type))
                block.cleanup.push_back({ .local = local, .close = *close });
        }
    }
}

LocalId Lowerer::bindDefinition(syntax::Binding const& binding, bool isMutable)
{
    auto const local = bindName(*binding.target, isMutable);
    _body.locals.at(std::to_underlying(local)).fixedArguments = fixedArgumentsOf(binding.parameters);
    return local;
}

ExprId Lowerer::rightSide(syntax::Binding const& binding)
{
    if (!binding.parameters.empty())
        return lambda(binding.parameters,
                      *binding.body,
                      typeOf(binding.target->id),
                      functionRange(binding),
                      &binding,
                      binding.type);
    if (auto const* const whole = wholeLambda(binding))
    {
        auto const& function = std::get<syntax::Lambda>(whole->node);
        return lambda(
            function.parameters, *function.body, typeOf(*whole), whole->range, &binding, function.type);
    }
    return lower(*binding.body);
}

LocalId Lowerer::letValue(syntax::Let const& let,
                          syntax::Binding const& binding,
                          SourceRange range,
                          OpenBlock& block)
{
    auto const isMutable = let.kind == syntax::LetKind::Mutable;
    auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
    if (name == nullptr)
    {
        return letParts(let, binding, range, block);
    }
    auto const value = rightSide(binding);
    auto const local = bindDefinition(binding, isMutable);
    block.add(add(typedtree::LetExpr { .local = local, .name = name->name, .isMutable = isMutable },
                  _unit,
                  range,
                  { value }));
    return local;
}

LocalId Lowerer::letParts(syntax::Let const& let,
                          syntax::Binding const& binding,
                          SourceRange range,
                          OpenBlock& block)
{
    auto const value = rightSide(binding);
    auto const whole = newLocal(_tree.expr(value).type);
    block.add(add(typedtree::LetExpr { .local = whole, .name = {} }, _unit, range, { value }));

    auto const found = namesOf(*binding.target);
    if (found.size() > MaxPartNames)
    {
        notSupported(binding.target->range, not_lowered::LargePatterns);
        return whole;
    }
    auto const isMutable = let.kind == syntax::LetKind::Mutable;
    for (auto const* const name: found)
    {
        auto const& text = std::get<syntax::NamePattern>(name->node).name;
        auto names = PatternNames { .areCopies = true, .only = text, .copies = {}, .locals = {} };
        auto const parts = pattern(*binding.target, names);
        auto const part = localAt(names.copies.front().second, name->range);
        auto const content =
            takeApart(localAt(whole, binding.target->range), parts, part, binding.target->range);
        block.add(add(
            typedtree::LetExpr { .local = bindName(*name, isMutable), .name = text, .isMutable = isMutable },
            _unit,
            name->range,
            { content }));
    }
    return whole;
}

ExprId Lowerer::letRec(std::span<syntax::Binding const> bindings,
                       std::span<LocalId const> locals,
                       SourceRange range)
{
    auto names = std::vector<typedtree::RecName> {};
    auto lambdas = std::vector<ExprId> {};
    for (auto const& [binding, local]: std::views::zip(bindings, locals))
    {
        auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
        names.push_back({ .local = local, .name = name == nullptr ? std::string {} : name->name });
        lambdas.push_back(rightSide(binding));
        if (!std::holds_alternative<typedtree::LambdaExpr>(_tree.expr(lambdas.back()).kind))
            notSupported(binding.range, not_lowered::RecursiveValues);
    }
    return add(typedtree::LetRecExpr { std::move(names) }, _unit, range, std::move(lambdas));
}

// }}}
// {{{ Copies of generic definitions

std::set<uint32_t> Lowerer::variablesOf(std::span<syntax::Binding const> bindings) const
{
    auto variables = std::set<uint32_t> {};
    for (auto const& binding: bindings)
        if (auto const known = _file.generics.find(binding.target->id); known != _file.generics.end())
            variables.insert(known->second.variables.begin(), known->second.variables.end());
    return variables;
}

bool Lowerer::deferGeneric(std::span<syntax::Binding const> bindings,
                           SourceRange range,
                           syntax::Recursion recursion,
                           OpenBlock& block)
{
    auto const variables = variablesOf(bindings);
    if (variables.empty())
        return false;

    auto& group =
        block.groups.emplace_back(GenericGroup { .bindings = bindings,
                                                 .range = range,
                                                 .recursion = recursion,
                                                 .variables = { variables.begin(), variables.end() },
                                                 .first = {},
                                                 .copies = {},
                                                 .numbers = {},
                                                 .current = {},
                                                 .frame = _body.frames.size() - 1,
                                                 .place = block.statements.size() - 1 });
    for (auto const index: std::views::iota(std::size_t { 0 }, bindings.size()))
    {
        auto const* const target = targetOf(bindings[index].target->id);
        if (target == nullptr || !std::holds_alternative<LocalRef>(*target))
            continue;
        auto name = GenericName { .group = &group, .index = index, .positions = {} };
        if (auto const known = _file.generics.find(bindings[index].target->id); known != _file.generics.end())
            for (auto const variable: known->second.variables)
                name.positions.push_back(static_cast<std::size_t>(std::ranges::distance(
                    group.variables.begin(), std::ranges::lower_bound(group.variables, variable))));
        _body.generics.insert_or_assign(std::get<LocalRef>(*target).local, std::move(name));
    }
    std::ranges::copy(std::views::iota(std::size_t { 0 }, group.variables.size()),
                      std::back_inserter(group.first));
    if (bindings.size() > 1)
        relateVariables(group);
    return true;
}

void Lowerer::relateVariables(GenericGroup& group) const
{
    auto const placeOf = [&](uint32_t variable) {
        return static_cast<std::size_t>(std::ranges::distance(
            group.variables.begin(), std::ranges::lower_bound(group.variables, variable)));
    };
    auto const relate = [&](syntax::Expr const& use) {
        auto const* const target = targetOf(use.id);
        auto const* const local = target == nullptr ? nullptr : std::get_if<LocalRef>(target);
        auto const name = local == nullptr ? _body.generics.end() : _body.generics.find(local->local);
        auto const arguments = _file.typeArguments.find(use.id);
        if (name == _body.generics.end() || name->second.group != &group
            || arguments == _file.typeArguments.end())
            return;
        for (auto const& [position, argument]: std::views::zip(name->second.positions, arguments->second))
        {
            auto const* const variable = typeAs<typedtree::TypeVariable>(argument);
            if (variable == nullptr || !std::ranges::contains(group.variables, variable->index))
                continue;
            auto const inside = group.first[placeOf(variable->index)];
            auto const used = group.first[position];
            std::ranges::replace(group.first, std::max(inside, used), std::min(inside, used));
        }
    };
    auto const walk = [&](this auto const& self, auto const& node) -> void {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Expr>)
            if (std::holds_alternative<syntax::Name>(node.node))
                relate(node);
        syntax::forEachChild(node, self);
    };
    for (auto const& binding: group.bindings)
        walk(*binding.body);
}

std::optional<LocalId> Lowerer::copyFor(syntax::Expr const& use, GenericName const& name)
{
    auto& group = *name.group;
    // Inside a `let rec`, its names have the types of the copy that is being lowered.
    if (group.current)
        return group.copies[*group.current].locals[name.index];

    // A variable that this definition does not mention can stand for any type; this one meets every limit.
    auto arguments = std::vector(group.variables.size(), primitive(typedtree::Primitive::I64));
    for (auto const& [position, argument]: std::views::zip(name.positions, typeArgumentsOf(use.id)))
        for (auto const index: std::views::iota(std::size_t { 0 }, arguments.size()))
            if (group.first[index] == group.first[position])
                arguments[index] = argument;

    auto const known = group.numbers.find(arguments);
    if (known != group.numbers.end())
        return group.copies[known->second].locals[name.index];
    if (_exprCount > (MaxGrowth * _file.resolved.file.nodeCount) + AlwaysAllowed)
    {
        notSupported(use.range, not_lowered::Copies);
        return std::nullopt;
    }

    // The locals belong to the block of the definition, and their types are those of this copy.
    auto copy = GenericGroup::Copy { .arguments = arguments, .locals = {} };
    auto outside = enterCopy(group, arguments);
    for (auto const& binding: group.bindings)
    {
        copy.locals.push_back(newLocal(typeOf(binding.target->id)));
        auto& local = _body.locals.back();
        local.frame = group.frame;
        local.fixedArguments = fixedArgumentsOf(binding.parameters);
    }
    leaveCopy(std::move(outside));
    auto const result = copy.locals[name.index];
    group.numbers.emplace(std::move(arguments), group.copies.size());
    group.copies.push_back(std::move(copy));
    return result;
}

Lowerer::Replacement Lowerer::enterCopy(GenericGroup const& group, std::span<TypeId const> arguments)
{
    auto variables = _body.replacement.variables;
    for (auto const& [variable, argument]: std::views::zip(group.variables, arguments))
        variables.insert_or_assign(variable, argument);
    return std::exchange(_body.replacement, Replacement { .variables = std::move(variables), .types = {} });
}

std::vector<ExprId> Lowerer::copiesOf(GenericGroup& group)
{
    auto statements = std::vector<ExprId> {};
    // Without a copy the tree has nothing of it, so its clauses are listed around it.
    if (group.copies.empty())
        for (auto const& binding: group.bindings)
            leaveOut(allClausesIn(binding));
    for (auto const index: std::views::iota(std::size_t { 0 }, group.copies.size()))
    {
        auto const& copy = group.copies[index];
        group.current = index;
        auto outside = enterCopy(group, copy.arguments);
        if (group.recursion == syntax::Recursion::Recursive)
        {
            statements.push_back(letRec(group.bindings, copy.locals, group.range));
        }
        else
        {
            auto const& binding = group.bindings.front();
            auto const value = rightSide(binding);
            statements.push_back(
                add(typedtree::LetExpr { .local = copy.locals.front(),
                                         .name = std::get<syntax::NamePattern>(binding.target->node).name },
                    _unit,
                    group.range,
                    { value }));
        }
        leaveCopy(std::move(outside));
    }
    group.current.reset();
    return statements;
}

// }}}
// {{{ Other statements

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::While const& loop)
{
    auto const condition = lower(*loop.condition);
    auto const body = lower(*loop.body);
    return add(typedtree::WhileExpr {}, _unit, statement.range, { condition, body });
}

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::For const& loop)
{
    return loopOver({ .pattern = *loop.pattern, .source = *loop.source, .bodyRange = loop.body->range },
                    statement.range,
                    [&] { return lower(*loop.body); });
}

ExprId Lowerer::loopOver(LoopHead const& head, SourceRange place, std::function<ExprId()> const& lowerBody)
{
    auto const* source = &head.source;
    while (auto const* const paren = std::get_if<syntax::Paren>(&source->node))
        source = paren->inner.get();

    // A range of numbers is counted, without a list.
    auto const* const range = std::get_if<syntax::Range>(&source->node);
    auto const isCounted = range != nullptr && !isText(typeOf(*range->first));
    auto children = std::vector<ExprId> {};
    if (isCounted)
    {
        children.push_back(lower(*range->first));
        children.push_back(range->step
                               ? lower(*range->step)
                               : add(typedtree::IntExpr { "1" }, typeOf(*range->first), source->range));
        children.push_back(lower(*range->last));
    }
    else
    {
        children.push_back(lower(*source));
    }

    auto const& target = head.pattern;
    auto const* const name = std::get_if<syntax::NamePattern>(&target.node);
    auto const local = name == nullptr ? newLocal(typeOf(target.id)) : bindName(target);
    auto const parts = name == nullptr && hasNames(target) ? std::optional { pattern(target) } : std::nullopt;
    auto body = lowerBody();
    if (parts)
        body = takeApart(localAt(local, target.range), *parts, body, head.bodyRange);
    children.push_back(body);

    auto const text = name == nullptr ? std::string {} : name->name;
    auto const isSequence = typeAs<typedtree::SeqType>(_tree.expr(children.front()).type) != nullptr;
    auto const kind = [&]() -> typedtree::ExprKind {
        if (isCounted)
            return typedtree::ForRangeExpr { .local = local, .name = text };
        if (isSequence)
            return typedtree::ForSeqExpr { .local = local, .name = text };
        return typedtree::ForListExpr { .local = local, .name = text };
    };
    return add(kind(), _unit, place, std::move(children));
}

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::Break const& /*node*/)
{
    return add(typedtree::BreakExpr {}, _unit, statement.range);
}

ExprId Lowerer::statement(syntax::Stmt const& statement, syntax::Continue const& /*node*/)
{
    return add(typedtree::ContinueExpr {}, _unit, statement.range);
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::ImportStmt const& /*node*/)
{
    return std::nullopt; // See useModule().
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::OpenStmt const& /*node*/)
{
    return std::nullopt;
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::Assert const& /*node*/)
{
    return std::nullopt;
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::Assume const& /*node*/)
{
    return std::nullopt;
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::TypeDecl const& /*type*/)
{
    return std::nullopt; // See declareType().
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::ModuleDecl const& /*node*/)
{
    return std::nullopt; // The resolver reports one inside a function.
}

std::nullopt_t Lowerer::statement(syntax::Stmt const& /*statement*/, syntax::ErrorStmt const& /*node*/)
{
    return std::nullopt;
}

// }}}

} // namespace endo::frontend
