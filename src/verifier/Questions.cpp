// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cassert>
#include <format>
#include <functional>
#include <map>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <verifier/Questions.hpp>

namespace endo::verifier
{

namespace
{
    using namespace typedtree;

    /// The limits of a number type.
    struct Limits
    {
        Primitive type {};
        std::string_view least;
        std::string_view most;
    };

    constexpr auto AllLimits = std::to_array<Limits>({
        { .type = Primitive::I8, .least = "-128", .most = "127" },
        { .type = Primitive::I16, .least = "-32768", .most = "32767" },
        { .type = Primitive::I32, .least = "-2147483648", .most = "2147483647" },
        { .type = Primitive::I64, .least = "-9223372036854775808", .most = "9223372036854775807" },
        { .type = Primitive::U8, .least = "0", .most = "255" },
        { .type = Primitive::U16, .least = "0", .most = "65535" },
        { .type = Primitive::U32, .least = "0", .most = "4294967295" },
        { .type = Primitive::U64, .least = "0", .most = "18446744073709551615" },
    });

    /// What is known at a place of the program.
    struct State
    {
        TermId path {};                   ///< False if the program never gets there.
        std::map<LocalId, TermId> locals; ///< The values of the locals so far.
    };

    /// Follows the code of a tree.
    class Walk
    {
      public:
        explicit Walk(Tree const& tree): _tree { tree }
        {
            // A mark that nothing below looks at stays open.
            for (auto const index: std::views::iota(std::size_t { 0 }, tree.marks().size()))
                _result.questions.push_back({ .mark = MarkId { static_cast<std::uint32_t>(index) },
                                              .path = terms().truth(true),
                                              .claim = {} });
        }

        [[nodiscard]] Questions run() &&
        {
            for (auto const& binding: _tree.bindings())
                _globals.push_back(unknown(binding.type, binding.name));
            for (auto const& binding: _tree.bindings())
                if (auto const* const function = std::get_if<Function>(&binding.definition))
                {
                    _state = { .path = terms().truth(true), .locals = {} };
                    bind(function->params);
                    evaluate(function->body);
                }
            _state = { .path = terms().truth(true), .locals = {} };
            _isInMain = true;
            for (auto const statement: _tree.main().statements)
                evaluate(statement);
            return std::move(_result);
        }

      private:
        [[nodiscard]] Terms& terms() noexcept { return _result.terms; }

        // {{{ Types

        [[nodiscard]] PrimitiveInfo const* primitiveOf(TypeId type) const
        {
            auto const* const primitive = std::get_if<PrimitiveType>(&_tree.types()[type]);
            return primitive == nullptr ? nullptr : &primitiveInfo(primitive->primitive);
        }

        [[nodiscard]] bool isWhole(TypeId type) const
        {
            auto const* const info = primitiveOf(type);
            return info != nullptr
                   && (info->numberClass == NumberClass::Signed || info->numberClass == NumberClass::Unsigned
                       || info->numberClass == NumberClass::BigInt);
        }

        [[nodiscard]] Limits const* limitsOf(TypeId type) const
        {
            auto const* const info = primitiveOf(type);
            if (info == nullptr)
                return nullptr;
            auto const limits = std::ranges::find(AllLimits, info->primitive, &Limits::type);
            return limits == AllLimits.end() ? nullptr : &*limits;
        }

        [[nodiscard]] Sort sortOf(TypeId type) const
        {
            if (isWhole(type))
                return Sort::Integer;
            auto const* const info = primitiveOf(type);
            return info != nullptr && info->primitive == Primitive::Bool ? Sort::Truth : Sort::Value;
        }

        /// @return Whether two values of a type are equal exactly if they are the same value. Not so for
        /// floats,
        ///         and for named types, which can compare only a part.
        [[nodiscard]] bool isEqualIfSame(TypeId type) const
        {
            auto const& kind = _tree.types()[type];
            if (auto const* const info = primitiveOf(type))
                return info->numberClass != NumberClass::Float;
            auto const isPlain =
                std::holds_alternative<ListType>(kind) || std::holds_alternative<OptionType>(kind)
                || std::holds_alternative<ResultType>(kind) || std::holds_alternative<TupleType>(kind);
            return isPlain
                   && std::ranges::all_of(partsOf(kind), [&](TypeId part) { return isEqualIfSame(part); });
        }

        [[nodiscard]] TermId isWithin(Limits const& limits, TermId value)
        {
            return terms().both(terms().atMost(terms().number(std::string { limits.least }), value),
                                terms().atMost(value, terms().number(std::string { limits.most })));
        }

        TermId withLimits(TypeId type, TermId value)
        {
            if (auto const* const limits = limitsOf(type))
                terms().always(value, isWithin(*limits, value));
            return value;
        }

        [[nodiscard]] TermId unknown(TypeId type, std::string_view name = {})
        {
            return withLimits(type, terms().unknown(sortOf(type), name));
        }

        /// @return A part of a value that cannot change, so that the same part is the same term.
        [[nodiscard]] TermId partOf(TermId value,
                                    std::string_view name,
                                    TypeId type,
                                    std::vector<TermId> more = {})
        {
            more.insert(more.begin(), value);
            return withLimits(
                type,
                terms().apply(std::format("{}:{}", name, std::to_underlying(type)), sortOf(type), more));
        }

        // }}}
        // {{{ Lists and cases

        [[nodiscard]] TermId lengthOf(TermId list)
        {
            auto const length = terms().apply("length", Sort::Integer, { list });
            terms().always(length, terms().atMost(terms().number(0), length));
            return length;
        }

        [[nodiscard]] TermId tailOf(TermId list)
        {
            auto const tail = terms().apply("tail", Sort::Value, { list });
            auto const length = lengthOf(list);
            auto const isEmpty = terms().equal(length, terms().number(0));
            terms().always(
                tail,
                terms().either(isEmpty,
                               terms().equal(terms().add(lengthOf(tail), terms().number(1)), length)));
            return tail;
        }

        [[nodiscard]] TermId elementOf(TermId list, TermId index, TypeId type)
        {
            return partOf(list, "element", type, { index });
        }

        [[nodiscard]] TermId isCase(TermId value, std::string const& name)
        {
            auto const number =
                _cases.try_emplace(name, static_cast<std::int64_t>(_cases.size())).first->second;
            return terms().equal(terms().apply("case", Sort::Integer, { value }), terms().number(number));
        }

        /// @return A new value of which something is known.
        [[nodiscard]] TermId made(TypeId type, std::function<TermId(TermId)> const& fact)
        {
            auto const value = unknown(type);
            terms().always(value, fact(value));
            return value;
        }

        // }}}
        // {{{ States

        void assume(TermId fact) { _state.path = terms().both(_state.path, fact); }

        /// The program does not go on here.
        void leave() { _state.path = terms().truth(false); }

        /// Asks whether the check of a mark can fail. Behind it, it has not.
        /// @param claim Nothing if that is not known.
        void ask(Expr const& expr, MarkKind kind, std::optional<TermId> claim)
        {
            auto const mark =
                std::ranges::find(expr.marks, kind, [&](MarkId id) { return _tree.mark(id).kind; });
            if (mark == expr.marks.end())
                return;
            auto& question = _result.questions.at(std::to_underlying(*mark));
            question.path = _state.path;
            question.claim = claim;
            if (claim)
                assume(*claim);
        }

        /// Evaluates one of two parts of the program.
        TermId choose(TermId condition,
                      std::function<TermId()> const& then,
                      std::function<TermId()> const& otherwise)
        {
            auto const before = _state;
            assume(condition);
            auto const thenPath = _state.path;
            auto const first = then();
            auto const afterThen = std::exchange(_state, before);
            assume(terms().negation(condition));
            auto const elsePath = _state.path;
            auto const second = otherwise();
            if (terms().isFalse(_state.path))
            {
                _state = afterThen;
                return first;
            }
            if (terms().isFalse(afterThen.path))
                return second;
            auto const isUnchanged = afterThen.path == thenPath && _state.path == elsePath;
            _state.path = isUnchanged ? before.path : terms().either(afterThen.path, _state.path);
            for (auto& [local, value]: _state.locals)
                if (auto const other = afterThen.locals.find(local); other != afterThen.locals.end())
                    value = terms().choose(condition, other->second, value);
            return terms()[first].sort == terms()[second].sort ? terms().choose(condition, first, second)
                                                               : second;
        }

        /// What a part of the program can assign to is not known any more.
        void forgetAssignedIn(std::span<ExprId const> parts)
        {
            for (auto const part: parts)
                visitBelow(part, [&](Expr const& expr) {
                    auto const* const assignment = std::get_if<AssignExpr>(&expr.kind);
                    auto const* const local =
                        assignment == nullptr ? nullptr : std::get_if<LocalRef>(&assignment->target);
                    if (local != nullptr && _state.locals.contains(local->local))
                        _state.locals[local->local] =
                            unknown(_tree.expr(expr.children.front()).type, _names[local->local]);
                });
        }

        void visitBelow(ExprId id, std::function<void(Expr const&)> const& visit)
        {
            auto const& expr = _tree.expr(id);
            visit(expr);
            for (auto const child: expr.children)
                visitBelow(child, visit);
            for (auto const& arm: armsOf(expr))
            {
                if (arm.guard)
                    visitBelow(*arm.guard, visit);
                visitBelow(arm.body, visit);
            }
            if (auto const* const command = std::get_if<CommandExpr>(&expr.kind))
                for (auto const operand: operandsOf(*command))
                    visitBelow(operand, visit);
        }

        [[nodiscard]] bool hasBreak(ExprId id)
        {
            auto found = false;
            visitBelow(
                id, [&](Expr const& expr) { found = found || std::holds_alternative<BreakExpr>(expr.kind); });
            return found;
        }

        /// Evaluates code that runs later, or never: it leaves nothing behind here.
        void aside(std::function<void()> const& code)
        {
            auto const before = _state;
            code();
            _state = before;
        }

        void define(LocalId local, std::string_view name, TermId value)
        {
            _names.insert_or_assign(local, name);
            _state.locals.insert_or_assign(local, value);
        }

        void bind(std::span<Param const> params)
        {
            for (auto const& param: params)
                define(param.local, param.name, unknown(param.type, param.name));
        }

        // }}}
        // {{{ Patterns

        /// Binds the names of a pattern.
        /// @return Whether it matches a value.
        [[nodiscard]] TermId matches(PatternId id, TermId value)
        {
            auto const& pattern = _tree.pattern(id);
            return std::visit([&](auto const& kind) { return matches(kind, pattern, value); }, pattern.kind);
        }

        [[nodiscard]] TermId matches(WildcardPattern const&, Pattern const&, TermId)
        {
            return terms().truth(true);
        }

        [[nodiscard]] TermId matches(BindPattern const& kind, Pattern const&, TermId value)
        {
            define(kind.local, kind.name, value);
            return terms().truth(true);
        }

        [[nodiscard]] TermId matches(AsPattern const& kind, Pattern const& pattern, TermId value)
        {
            define(kind.local, kind.name, value);
            return matches(pattern.children.front(), value);
        }

        [[nodiscard]] TermId matches(LiteralPattern const& kind, Pattern const& pattern, TermId value)
        {
            if (auto const* const number = std::get_if<IntExpr>(&kind.value);
                number != nullptr && isWhole(pattern.type))
                return terms().equal(value, terms().number(number->value));
            if (auto const* const truth = std::get_if<BoolExpr>(&kind.value))
                return terms().equal(value, terms().truth(truth->value));
            if (auto const* const text = std::get_if<StringExpr>(&kind.value))
                return terms().equal(value, textOf(text->value));
            if (std::holds_alternative<UnitExpr>(kind.value))
                return terms().truth(true);
            return terms().unknown(Sort::Truth);
        }

        [[nodiscard]] TermId matchesParts(Pattern const& pattern,
                                          TermId condition,
                                          std::function<TermId(std::size_t, TypeId)> const& part)
        {
            for (auto const& [index, child]: std::views::enumerate(pattern.children))
                condition = terms().both(
                    condition,
                    matches(child, part(static_cast<std::size_t>(index), _tree.pattern(child).type)));
            return condition;
        }

        [[nodiscard]] TermId matches(TuplePattern const&, Pattern const& pattern, TermId value)
        {
            return matchesParts(pattern, terms().truth(true), [&](std::size_t index, TypeId type) {
                return partOf(value, std::format("part.{}", index), type);
            });
        }

        [[nodiscard]] TermId matches(ListPattern const&, Pattern const& pattern, TermId value)
        {
            auto const length = terms().number(static_cast<std::int64_t>(pattern.children.size()));
            return matchesParts(
                pattern, terms().equal(lengthOf(value), length), [&](std::size_t index, TypeId type) {
                    return elementOf(value, terms().number(static_cast<std::int64_t>(index)), type);
                });
        }

        [[nodiscard]] TermId matches(ConsPattern const&, Pattern const& pattern, TermId value)
        {
            auto const isLong = terms().less(terms().number(0), lengthOf(value));
            return matchesParts(pattern, isLong, [&](std::size_t index, TypeId type) {
                return index == 0 ? elementOf(value, terms().number(0), type) : tailOf(value);
            });
        }

        [[nodiscard]] TermId matches(RecordPattern const& kind, Pattern const& pattern, TermId value)
        {
            return matchesParts(pattern, terms().truth(true), [&](std::size_t index, TypeId type) {
                return partOf(value, "field." + kind.fields.at(index), type);
            });
        }

        [[nodiscard]] TermId matches(CasePattern const& kind, Pattern const& pattern, TermId value)
        {
            return matchesParts(pattern, isCase(value, kind.name), [&](std::size_t index, TypeId type) {
                return partOf(value, std::format("case.{}.{}", kind.name, index), type);
            });
        }

        [[nodiscard]] TermId matches(OrPattern const&, Pattern const& pattern, TermId value)
        {
            // Each alternative binds the same names, and the first one that matches counts.
            auto condition = matches(pattern.children.front(), value);
            for (auto const child: pattern.children | std::views::drop(1))
            {
                auto const before = _state.locals;
                auto const next = matches(child, value);
                for (auto& [local, bound]: _state.locals)
                    if (auto const earlier = before.find(local); earlier != before.end())
                        bound = terms().choose(condition, earlier->second, bound);
                condition = terms().either(condition, next);
            }
            return condition;
        }

        /// Evaluates the first arm that matches. That there is one has been checked.
        TermId evaluateArms(std::span<Arm const> arms, TermId value, TypeId type)
        {
            auto const& arm = arms.front();
            auto condition = matches(arm.pattern, value);
            if (arm.guard)
            {
                auto const before = _state.path;
                assume(condition);
                condition = terms().both(condition, evaluate(*arm.guard));
                // A guard has no part in which the program could end, but its checks have passed.
                _state.path = before;
            }
            if (arms.size() == 1)
            {
                assume(condition);
                return evaluate(arm.body);
            }
            return choose(
                condition,
                [&] { return evaluate(arm.body); },
                [&] { return evaluateArms(arms.subspan(1), value, type); });
        }

        // }}}
        // {{{ Expressions

        TermId evaluate(ExprId id)
        {
            auto const& expr = _tree.expr(id);
            return std::visit([&](auto const& kind) { return evaluate(kind, expr); }, expr.kind);
        }

        std::vector<TermId> evaluateChildren(Expr const& expr)
        {
            auto values = std::vector<TermId> {};
            for (auto const child: expr.children)
                values.push_back(evaluate(child));
            return values;
        }

        /// Of any other expression, only that it evaluates its children is known.
        TermId evaluate(auto const&, Expr const& expr)
        {
            evaluateChildren(expr);
            return unknown(expr.type);
        }

        TermId evaluate(IntExpr const& kind, Expr const& expr)
        {
            return isWhole(expr.type) ? terms().number(kind.value) : unknown(expr.type);
        }

        TermId evaluate(BoolExpr const& kind, Expr const&) { return terms().truth(kind.value); }

        [[nodiscard]] TermId textOf(std::string const& text)
        {
            auto const number = _texts.try_emplace(text, _texts.size()).first->second;
            return terms().apply(std::format("text.{}", number), Sort::Value, {});
        }

        TermId evaluate(StringExpr const& kind, Expr const&) { return textOf(kind.value); }

        TermId evaluate(LocalExpr const& kind, Expr const& expr)
        {
            auto const local = _state.locals.find(kind.local);
            return local == _state.locals.end() ? unknown(expr.type) : local->second;
        }

        TermId evaluate(TopLevelExpr const& kind, Expr const& expr)
        {
            // Anything that is called can change these.
            if (_tree.binding(kind.target.binding).isMutable || sortOf(expr.type) == Sort::Value)
                return unknown(expr.type);
            if (auto const value = _values.find(kind.target.binding); _isInMain && value != _values.end())
                return value->second;
            return _globals.at(std::to_underlying(kind.target.binding));
        }

        TermId evaluate(InitTopLevelExpr const& kind, Expr const& expr)
        {
            auto const value = evaluate(expr.children.front());
            _values.insert_or_assign(kind.binding, value);
            return unknown(expr.type);
        }

        TermId evaluate(LetExpr const& kind, Expr const& expr)
        {
            define(kind.local, kind.name, evaluate(expr.children.front()));
            return unknown(expr.type);
        }

        TermId evaluate(AssignExpr const& kind, Expr const& expr)
        {
            auto const value = evaluate(expr.children.front());
            if (auto const* const local = std::get_if<LocalRef>(&kind.target))
                _state.locals.insert_or_assign(local->local, value);
            return unknown(expr.type);
        }

        TermId evaluate(BlockExpr const&, Expr const& expr) { return evaluateChildren(expr).back(); }

        TermId evaluate(ArithExpr const& kind, Expr const& expr)
        {
            auto const left = evaluate(expr.children.at(0));
            auto const right = evaluate(expr.children.at(1));
            if (!isWhole(expr.type))
            {
                for (auto const mark:
                     { MarkKind::DivisionByZero, MarkKind::NegativeExponent, MarkKind::Overflow })
                    ask(expr, mark, std::nullopt);
                return unknown(expr.type);
            }
            auto const zero = terms().number(0);
            auto const fits = [&](TermId value) {
                if (auto const* const limits = limitsOf(expr.type))
                    ask(expr, MarkKind::Overflow, isWithin(*limits, value));
                return value;
            };
            switch (kind.op)
            {
                case ArithOp::Add: return fits(terms().add(left, right));
                case ArithOp::Sub: return fits(terms().subtract(left, right));
                case ArithOp::Mul: return fits(terms().multiply(left, right));
                case ArithOp::Div:
                    ask(expr, MarkKind::DivisionByZero, terms().negation(terms().equal(right, zero)));
                    return fits(terms().quotient(left, right));
                case ArithOp::Mod:
                    ask(expr, MarkKind::DivisionByZero, terms().negation(terms().equal(right, zero)));
                    return terms().remainder(left, right);
                case ArithOp::Pow: break;
            }
            ask(expr, MarkKind::NegativeExponent, terms().atMost(zero, right));
            auto const& exponent = terms()[right];
            if (exponent.operation == Operation::Number && exponent.text.size() == 1)
            {
                auto power = terms().number(1);
                for ([[maybe_unused]] auto const step: std::views::iota(0, exponent.text.front() - '0'))
                    power = terms().multiply(power, left);
                return fits(power);
            }
            ask(expr, MarkKind::Overflow, std::nullopt);
            return unknown(expr.type);
        }

        TermId evaluate(NegateExpr const&, Expr const& expr)
        {
            auto const value = evaluate(expr.children.front());
            if (!isWhole(expr.type))
                return unknown(expr.type);
            auto const negated = terms().subtract(terms().number(0), value);
            if (auto const* const limits = limitsOf(expr.type))
                ask(expr, MarkKind::Overflow, isWithin(*limits, negated));
            return negated;
        }

        /// @return Whether an expression is written `[]`.
        [[nodiscard]] bool isEmptyList(ExprId id) const
        {
            auto const& expr = _tree.expr(id);
            return std::holds_alternative<ListExpr>(expr.kind) && expr.children.empty();
        }

        TermId evaluate(CompareExpr const& kind, Expr const& expr)
        {
            auto const left = evaluate(expr.children.at(0));
            auto const right = evaluate(expr.children.at(1));
            auto const type = _tree.expr(expr.children.at(0)).type;
            if (kind.op == CompareOp::Eq || kind.op == CompareOp::Ne)
            {
                auto const areEqual = [&] {
                    if (isEmptyList(expr.children.at(1)))
                        return terms().equal(lengthOf(left), terms().number(0));
                    if (isEmptyList(expr.children.at(0)))
                        return terms().equal(lengthOf(right), terms().number(0));
                    return isEqualIfSame(type) ? terms().equal(left, right) : terms().unknown(Sort::Truth);
                }();
                return kind.op == CompareOp::Eq ? areEqual : terms().negation(areEqual);
            }
            if (!isWhole(type))
                return terms().unknown(Sort::Truth);
            switch (kind.op)
            {
                case CompareOp::Lt: return terms().less(left, right);
                case CompareOp::Le: return terms().atMost(left, right);
                case CompareOp::Gt: return terms().less(right, left);
                default: return terms().atMost(right, left);
            }
        }

        TermId evaluate(AndExpr const&, Expr const& expr)
        {
            return choose(
                evaluate(expr.children.at(0)),
                [&] { return evaluate(expr.children.at(1)); },
                [&] { return terms().truth(false); });
        }

        TermId evaluate(OrExpr const&, Expr const& expr)
        {
            return choose(
                evaluate(expr.children.at(0)),
                [&] { return terms().truth(true); },
                [&] { return evaluate(expr.children.at(1)); });
        }

        TermId evaluate(NotExpr const&, Expr const& expr)
        {
            return terms().negation(evaluate(expr.children.front()));
        }

        TermId evaluate(ConvertExpr const&, Expr const& expr)
        {
            auto const value = evaluate(expr.children.front());
            if (!isWhole(expr.type) || !isWhole(_tree.expr(expr.children.front()).type))
            {
                ask(expr, MarkKind::Narrowing, std::nullopt);
                return unknown(expr.type);
            }
            if (auto const* const limits = limitsOf(expr.type))
                ask(expr, MarkKind::Narrowing, isWithin(*limits, value));
            return value;
        }

        TermId evaluate(IndexExpr const&, Expr const& expr)
        {
            auto const list = evaluate(expr.children.at(0));
            auto const index = evaluate(expr.children.at(1));
            ask(expr,
                MarkKind::Index,
                terms().both(terms().atMost(terms().number(0), index), terms().less(index, lengthOf(list))));
            return elementOf(list, index, expr.type);
        }

        TermId evaluate(IfExpr const&, Expr const& expr)
        {
            return choose(
                evaluate(expr.children.at(0)),
                [&] { return evaluate(expr.children.at(1)); },
                [&] { return evaluate(expr.children.at(2)); });
        }

        TermId evaluate(MatchExpr const& kind, Expr const& expr)
        {
            return evaluateArms(kind.arms, evaluate(expr.children.front()), expr.type);
        }

        TermId evaluate(WhileExpr const&, Expr const& expr)
        {
            // From here on, the names stand for the values in any round.
            forgetAssignedIn(expr.children);
            auto const start = _state;
            auto const condition = evaluate(expr.children.at(0));
            auto const atEnd = _state;
            assume(condition);
            evaluate(expr.children.at(1));
            _state = atEnd;
            assume(terms().negation(condition));
            if (hasBreak(expr.children.at(1)))
            {
                _state = start;
                forgetAssignedIn(expr.children);
            }
            return unknown(expr.type);
        }

        /// Evaluates the body of a `for`.
        /// @param known What is known about the element or number of any round.
        TermId evaluateRounds(LocalId local,
                              std::string const& name,
                              TypeId type,
                              ExprId body,
                              Expr const& expr,
                              std::function<TermId(TermId)> const& known)
        {
            forgetAssignedIn({ &body, 1 });
            auto const start = _state;
            auto const value = unknown(type, name);
            define(local, name, value);
            assume(known(value));
            evaluate(body);
            _state = start;
            forgetAssignedIn({ &body, 1 });
            return unknown(expr.type);
        }

        TermId evaluate(ForRangeExpr const& kind, Expr const& expr)
        {
            auto const first = evaluate(expr.children.at(0));
            auto const step = evaluate(expr.children.at(1));
            auto const last = evaluate(expr.children.at(2));
            auto const zero = terms().number(0);
            auto const type = _tree.expr(expr.children.at(0)).type;
            return evaluateRounds(kind.local, kind.name, type, expr.children.at(3), expr, [&](TermId value) {
                auto const isBetween = [&](TermId least, TermId most) {
                    return terms().both(terms().atMost(least, value), terms().atMost(value, most));
                };
                return terms().either(terms().both(terms().less(zero, step), isBetween(first, last)),
                                      terms().both(terms().less(step, zero), isBetween(last, first)));
            });
        }

        [[nodiscard]] TypeId elementTypeOf(TypeId type) const
        {
            auto const& kind = _tree.types()[type];
            if (auto const* const list = std::get_if<ListType>(&kind))
                return list->element;
            auto const* const sequence = std::get_if<SeqType>(&kind);
            return sequence == nullptr ? type : sequence->element;
        }

        TermId evaluate(ForListExpr const& kind, Expr const& expr)
        {
            auto const list = evaluate(expr.children.at(0));
            auto const isLong = terms().less(terms().number(0), lengthOf(list));
            auto const type = elementTypeOf(_tree.expr(expr.children.at(0)).type);
            return evaluateRounds(
                kind.local, kind.name, type, expr.children.at(1), expr, [&](TermId) { return isLong; });
        }

        TermId evaluate(ForSeqExpr const& kind, Expr const& expr)
        {
            evaluate(expr.children.at(0));
            auto const type = elementTypeOf(_tree.expr(expr.children.at(0)).type);
            return evaluateRounds(kind.local, kind.name, type, expr.children.at(1), expr, [&](TermId) {
                return terms().truth(true);
            });
        }

        TermId evaluate(BreakExpr const&, Expr const& expr)
        {
            leave();
            return unknown(expr.type);
        }

        TermId evaluate(ContinueExpr const&, Expr const& expr)
        {
            leave();
            return unknown(expr.type);
        }

        TermId evaluate(ExitWithExpr const&, Expr const& expr)
        {
            evaluateChildren(expr);
            leave();
            return unknown(expr.type);
        }

        TermId evaluate(UnreachableExpr const&, Expr const& expr)
        {
            ask(expr, MarkKind::Unreachable, terms().truth(false));
            leave();
            return unknown(expr.type);
        }

        TermId evaluate(TryWithExpr const& kind, Expr const& expr)
        {
            auto const start = _state;
            evaluate(expr.children.front());
            // The body can have been left at any place.
            _state = start;
            forgetAssignedIn(expr.children);
            auto const before = _state;
            evaluateArms(kind.arms, unknown(kind.catches), expr.type);
            _state = before;
            for (auto const& arm: kind.arms)
                forgetAssignedIn({ &arm.body, 1 });
            return unknown(expr.type);
        }

        TermId evaluate(TryFinallyExpr const&, Expr const& expr)
        {
            auto const start = _state;
            auto const value = evaluate(expr.children.at(0));
            auto const afterBody = std::exchange(_state, start);
            // It also runs if a check in the body has failed, or after Ctrl-C at any place there.
            forgetAssignedIn({ &expr.children.at(0), 1 });
            evaluate(expr.children.at(1));
            _state = afterBody;
            forgetAssignedIn({ &expr.children.at(1), 1 });
            return value;
        }

        TermId evaluate(LambdaExpr const& kind, Expr const& expr)
        {
            aside([&] {
                bind(kind.params);
                evaluate(expr.children.front());
            });
            return unknown(expr.type);
        }

        TermId evaluate(LetRecExpr const& kind, Expr const& expr)
        {
            for (auto const& [index, name]: std::views::enumerate(kind.names))
                define(
                    name.local,
                    name.name,
                    unknown(_tree.expr(expr.children.at(static_cast<std::size_t>(index))).type, name.name));
            evaluateChildren(expr);
            return unknown(expr.type);
        }

        TermId evaluate(LazyExpr const&, Expr const& expr)
        {
            aside([&] { evaluate(expr.children.front()); });
            return unknown(expr.type);
        }

        TermId evaluate(SeqExpr const&, Expr const& expr)
        {
            aside([&] { evaluate(expr.children.front()); });
            return unknown(expr.type);
        }

        TermId evaluate(CommandExpr const& kind, Expr const& expr)
        {
            for (auto const operand: operandsOf(kind))
                evaluate(operand);
            return unknown(expr.type);
        }

        /// @return A value whose parts are the children.
        TermId madeOfParts(Expr const& expr, std::function<std::string(std::size_t)> const& nameOf)
        {
            auto const parts = evaluateChildren(expr);
            return made(expr.type, [&](TermId value) {
                auto fact = terms().truth(true);
                for (auto const& [index, part]: std::views::enumerate(parts))
                {
                    auto const at = static_cast<std::size_t>(index);
                    auto const type = _tree.expr(expr.children.at(at)).type;
                    fact = terms().both(fact, terms().equal(partOf(value, nameOf(at), type), part));
                }
                return fact;
            });
        }

        TermId evaluate(TupleExpr const&, Expr const& expr)
        {
            return madeOfParts(expr, [](std::size_t index) { return std::format("part.{}", index); });
        }

        TermId evaluate(RecordExpr const& kind, Expr const& expr)
        {
            return madeOfParts(expr, [&](std::size_t index) { return "field." + kind.fields.at(index); });
        }

        TermId evaluate(FieldExpr const& kind, Expr const& expr)
        {
            return partOf(evaluate(expr.children.front()), "field." + kind.name, expr.type);
        }

        TermId evaluate(ListExpr const&, Expr const& expr)
        {
            auto const elements = evaluateChildren(expr);
            return made(expr.type, [&](TermId list) {
                auto fact =
                    terms().equal(lengthOf(list), terms().number(static_cast<std::int64_t>(elements.size())));
                for (auto const& [index, element]: std::views::enumerate(elements))
                    fact = terms().both(
                        fact,
                        terms().equal(elementOf(list, terms().number(index), elementTypeOf(expr.type)),
                                      element));
                return fact;
            });
        }

        TermId evaluate(CaseExpr const& kind, Expr const& expr)
        {
            if (kind.name == "::")
            {
                auto const parts = evaluateChildren(expr);
                return made(expr.type, [&](TermId list) {
                    auto const head = elementOf(list, terms().number(0), elementTypeOf(expr.type));
                    auto const length = terms().add(lengthOf(parts.at(1)), terms().number(1));
                    return terms().both(terms().equal(lengthOf(list), length),
                                        terms().both(terms().equal(head, parts.at(0)),
                                                     terms().equal(tailOf(list), parts.at(1))));
                });
            }
            auto const value = madeOfParts(
                expr, [&](std::size_t index) { return std::format("case.{}.{}", kind.name, index); });
            terms().always(value, isCase(value, kind.name));
            return value;
        }

        TermId evaluate(CallDirectExpr const& kind, Expr const& expr)
        {
            auto const arguments = evaluateChildren(expr);
            auto const* const builtin = std::get_if<BuiltinRef>(&kind.target);
            if (builtin == nullptr)
                return unknown(expr.type);
            auto const known = Known.find(builtin->name);
            if (known != Known.end())
                if (auto const value = (this->*known->second)(expr, arguments))
                    return *value;
            for (auto const mark: expr.marks)
                ask(expr, _tree.mark(mark).kind, std::nullopt);
            return unknown(expr.type);
        }

        // }}}
        // {{{ Built-in functions

        /// Says what a call gives; nothing if that is not known for these arguments.
        using Meaning = std::optional<TermId> (Walk::*)(Expr const&, std::span<TermId const>);

        std::optional<TermId> callExit(Expr const& expr, std::span<TermId const>)
        {
            leave();
            return unknown(expr.type);
        }

        std::optional<TermId> callNot(Expr const&, std::span<TermId const> arguments)
        {
            return terms().negation(arguments[0]);
        }

        std::optional<TermId> callLength(Expr const& expr, std::span<TermId const> arguments)
        {
            // The function gives it, so it fits in the type.
            return withLimits(expr.type, lengthOf(arguments[0]));
        }

        std::optional<TermId> callIsEmpty(Expr const&, std::span<TermId const> arguments)
        {
            return terms().equal(lengthOf(arguments[0]), terms().number(0));
        }

        std::optional<TermId> callAppend(Expr const& expr, std::span<TermId const> arguments)
        {
            return made(expr.type, [&](TermId list) {
                return terms().equal(lengthOf(list),
                                     terms().add(lengthOf(arguments[0]), lengthOf(arguments[1])));
            });
        }

        std::optional<TermId> callMin(Expr const& expr, std::span<TermId const> arguments)
        {
            if (!isWhole(expr.type))
                return std::nullopt;
            return terms().choose(terms().less(arguments[1], arguments[0]), arguments[1], arguments[0]);
        }

        std::optional<TermId> callMax(Expr const& expr, std::span<TermId const> arguments)
        {
            if (!isWhole(expr.type))
                return std::nullopt;
            return terms().choose(terms().less(arguments[0], arguments[1]), arguments[1], arguments[0]);
        }

        std::optional<TermId> callAbs(Expr const& expr, std::span<TermId const> arguments)
        {
            if (!isWhole(expr.type))
                return std::nullopt;
            auto const zero = terms().number(0);
            auto const value = terms().choose(
                terms().less(arguments[0], zero), terms().subtract(zero, arguments[0]), arguments[0]);
            if (auto const* const limits = limitsOf(expr.type))
                ask(expr, MarkKind::Overflow, isWithin(*limits, value));
            return value;
        }

        inline static auto const Known = std::map<std::string_view, Meaning> {
            { "abs", &Walk::callAbs },         { "append", &Walk::callAppend }, { "exit", &Walk::callExit },
            { "isEmpty", &Walk::callIsEmpty }, { "length", &Walk::callLength }, { "max", &Walk::callMax },
            { "min", &Walk::callMin },         { "not", &Walk::callNot },
        };

        // }}}

        Tree const& _tree;
        Questions _result;
        State _state;
        bool _isInMain = false;
        std::vector<TermId> _globals;               ///< The top-level values, as functions see them.
        std::map<BindingId, TermId> _values;        ///< The same for the top-level code, once they are there.
        std::map<LocalId, std::string> _names;      ///< What the program calls its locals.
        std::map<std::string, std::int64_t> _cases; ///< A number for each case of a union.
        std::map<std::string, std::size_t> _texts;  ///< A number for each text in the program.
    };
} // namespace

Questions questionsAbout(Tree const& tree)
{
    return Walk { tree }.run();
}

} // namespace endo::verifier
