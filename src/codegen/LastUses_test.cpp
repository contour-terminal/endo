// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <random>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/LastUses.hpp>
#include <typedtree/TestTree.hpp>

/// @file LastUses_test.cpp
/// Runs random functions twice: plainly, and with a count for each object by what findLastUses() says. Both
/// have to give the same, and at the end nothing may be left over or be used after its end.

using namespace endo::codegen;
using namespace endo::typedtree;
using endo::typedtree::test::TestTree;

namespace
{

/// The mistakes that a test can put in, to see that they are found.
enum class Mistake : uint8_t
{
    None,
    MovesTwice,     ///< Each use moves.
    NoStart,        ///< Paths release nothing at their start.
    NoSkip,         ///< Nothing is released where something is passed by.
    NoRefusal,      ///< Nothing is released when a guard is false.
    NoUnused,       ///< A value that nobody uses is kept.
    NoLeftBehind,   ///< Exits forget the operands that wait.
    NoAfterExit,    ///< Nothing is released after the `finally` parts that an exit passes.
    NoAfterFinally, ///< Nothing is released after a `finally` part.
    KeepsItself,    ///< A recursive function counts itself.
    CapturesMove,   ///< A function value takes what is still used.
    NoEnd,          ///< Nothing is released where names end.
    NoExit,         ///< Nothing is released before an exit.
    NoReplacing,    ///< An `assign` forgets the old value.
};

/// How a program ends, besides with a value.
enum class Stop : uint8_t
{
    Failed,  ///< It does something that has no result, such as calling a number.
    TooLong, ///< It takes too many steps.
};

struct Broken ///< A mistake in the counting.
{
    std::string what;
};

struct Object;
using Handle = std::shared_ptr<Object>; // so that the test itself is safe, whatever the counts say

/// A number, or an object.
struct Any
{
    int64_t number = 0;
    Handle object;
};

struct Object
{
    std::vector<Any> parts;        ///< Of a tuple its elements, of a function what it keeps.
    ExprId lambda {};              ///< Of a function: its code.
    bool isFunction = false;       ///< What it is.
    std::optional<LocalId> itself; ///< Of a recursive function: its name.
    int64_t users = 1;             ///< By the pass.
};

/// @return The value as a text, which is the same for both ways to run.
std::string describe(Any const& value)
{
    if (!value.object)
        return std::to_string(value.number);
    if (value.object->isFunction)
        return "fun";
    auto text = std::string { "(" };
    for (auto const& part: value.object->parts)
        text += describe(part) + " ";
    return text + ")";
}

struct Break
{
    ExprId from {};
};

struct Continue
{
    ExprId from {};
};

struct Exit
{
    ExprId from {};
    std::optional<TryId> target;
    Any value;
};

/// Runs a tree. Without a LastUses, it counts nothing.
class Machine
{
  public:
    Machine(Tree const& tree, LastUses const* uses, Mistake mistake):
        _tree { tree }, _uses { uses }, _mistake { mistake }
    {
    }

    Any function(ExprId body, std::map<LocalId, Any> locals)
    {
        auto const around = std::exchange(_waiting, {});
        if (++_depth > MostCalls)
            throw Stop::TooLong;
        auto frame = std::exchange(_locals, std::move(locals));
        auto result = Any {};
        try
        {
            result = path(body);
        }
        catch (Exit const& exit)
        {
            if (exit.target)
                throw Broken { "an exit without its handler" };
            result = exit.value;
        }
        --_depth;
        _locals = std::move(frame);
        _waiting = around;
        return result;
    }

    void release(Any const& value)
    {
        if (!value.object || _uses == nullptr)
            return;
        alive(value);
        if (--value.object->users != 0)
            return;
        --_objects;
        for (auto const& part: value.object->parts)
            release(part);
    }

    [[nodiscard]] int64_t objects() const noexcept { return _objects; }

  private:
    void alive(Any const& value) const
    {
        if (_uses != nullptr && value.object && value.object->users <= 0)
            throw Broken { "used after its end" };
    }

    [[nodiscard]] Any copy(Any const& value) const
    {
        alive(value);
        if (_uses != nullptr && value.object)
            ++value.object->users;
        return value;
    }

    Any make(std::vector<Any> parts)
    {
        ++_objects;
        return { .object = std::make_shared<Object>(Object { .parts = std::move(parts) }) };
    }

    void releaseLocals(std::map<ExprId, Locals> const& where, ExprId id, Mistake forgets)
    {
        if (_mistake == forgets)
            return;
        if (auto const found = where.find(id); found != where.end())
            for (auto const local: found->second)
                release(taken(local));
    }

    Any taken(LocalId local)
    {
        auto const found = _locals.find(local);
        if (found == _locals.end())
            throw Broken { "a local holds nothing" };
        auto value = found->second;
        if (_uses != nullptr)
            _locals.erase(found);
        return value;
    }

    Any path(ExprId id)
    {
        if (_uses != nullptr)
            releaseLocals(_uses->atStart, id, Mistake::NoStart);
        return run(id);
    }

    void skipped(ExprId id)
    {
        if (_uses != nullptr)
            releaseLocals(_uses->whenSkipped, id, Mistake::NoSkip);
    }

    void leave(ExprId id)
    {
        if (_uses == nullptr)
            return;
        releaseLocals(_uses->atExit, id, Mistake::NoExit);
        if (_mistake == Mistake::NoLeftBehind)
            return;
        for (auto const operand: _uses->leftBehind.at(id))
        {
            auto const found = std::ranges::find(_waiting, operand, &std::pair<ExprId, Any>::first);
            if (found == _waiting.end())
                throw Broken { "an operand that is not there" };
            release(found->second);
        }
    }

    void bind(ExprId id, LocalId local, Any value)
    {
        if (_uses != nullptr && _uses->unused.contains(id))
            drop(local, value);
        else
            give(local, std::move(value));
    }

    void give(LocalId local, Any value)
    {
        requireEmpty(local);
        _locals.insert_or_assign(local, std::move(value));
    }

    /// Releases a value at once that nobody uses.
    void drop(LocalId local, Any& value)
    {
        requireEmpty(local);
        if (_mistake != Mistake::NoUnused)
            release(value);
    }

    void requireEmpty(LocalId local) const
    {
        if (_uses != nullptr && _locals.contains(local))
            throw Broken { "the old value is still there" };
    }

    static int64_t number(Any const& value)
    {
        if (value.object)
            throw Stop::Failed;
        return value.number;
    }

    std::vector<Any> operands(std::span<ExprId const> ids)
    {
        auto const waiting = _waiting.size();
        for (auto const id: ids)
        {
            auto value = run(id);
            _waiting.emplace_back(id, std::move(value));
        }
        auto values = std::vector<Any> {};
        for (auto const& [id, value]: _waiting | std::views::drop(waiting))
            values.push_back(value);
        _waiting.resize(waiting);
        return values;
    }

    bool matches(PatternId id, Any const& value, std::vector<std::pair<LocalId, Any>>& names) const
    {
        auto const& pattern = _tree.pattern(id);
        if (auto const* const name = std::get_if<BindPattern>(&pattern.kind))
        {
            names.emplace_back(name->local, value);
            return true;
        }
        if (std::holds_alternative<WildcardPattern>(pattern.kind))
            return true;
        if (!value.object || value.object->isFunction
            || value.object->parts.size() != pattern.children.size())
            return false;
        for (auto const index: std::views::iota(std::size_t { 0 }, pattern.children.size()))
            if (!matches(pattern.children[index], value.object->parts[index], names))
                return false;
        return true;
    }

    Any arms(std::span<Arm const> all, ExprId id, Any const& value)
    {
        for (auto const& arm: all)
        {
            auto names = std::vector<std::pair<LocalId, Any>> {};
            alive(value);
            if (!matches(arm.pattern, value, names))
                continue;
            for (auto const& [local, part]: names)
                _locals.insert_or_assign(local, copy(part));
            if (arm.guard)
            {
                _waiting.emplace_back(id, value);
                auto const isRight = number(path(*arm.guard)) == 1;
                _waiting.pop_back();
                if (!isRight)
                {
                    if (_uses != nullptr)
                        releaseLocals(_uses->whenRefused, *arm.guard, Mistake::NoRefusal);
                    continue;
                }
            }
            release(value);
            return path(arm.body);
        }
        throw Stop::Failed;
    }

    /// @return Whether the loop goes on.
    bool round(ExprId body)
    {
        auto const waiting = _waiting.size();
        try
        {
            release(path(body));
        }
        catch (Break const&)
        {
            _waiting.resize(waiting);
            return false;
        }
        catch (Continue const&)
        {
            _waiting.resize(waiting);
        }
        return true;
    }

    Any run(ExprId id)
    {
        if (++_steps > (_uses == nullptr ? 5'000 : 20'000))
            throw Stop::TooLong;
        auto const& expr = _tree.expr(id);
        auto value = std::visit([&](auto const& kind) { return walk(id, expr, kind); }, expr.kind);
        if (_uses != nullptr)
            releaseLocals(_uses->atEnd, id, Mistake::NoEnd);
        return value;
    }

    template <typename Kind>
    Any walk(ExprId, Expr const&, Kind const&)
    {
        throw Broken { "a kind that this test does not know" };
    }

    /// A check that has failed.
    Any walk(ExprId, Expr const&, UnreachableExpr const&) { throw Stop::Failed; }

    Any walk(ExprId, Expr const&, IntExpr const& value) { return { .number = std::stoll(value.value) }; }

    Any walk(ExprId, Expr const&, UnitExpr const&) { return {}; }

    Any walk(ExprId id, Expr const&, LocalExpr const& local)
    {
        auto const moves =
            _uses != nullptr && (_uses->uses.at(id) == LocalUse::Moves || _mistake == Mistake::MovesTwice);
        if (moves)
            return taken(local.local);
        auto const found = _locals.find(local.local);
        if (found == _locals.end())
            throw Broken { "a local holds nothing" };
        return copy(found->second);
    }

    Any walk(ExprId, Expr const& expr, TupleExpr const&) { return make(operands(expr.children)); }

    Any walk(ExprId, Expr const& expr, BlockExpr const& block)
    {
        auto closing = std::vector<LocalId> {}; // what has its value by now
        auto const close = [&] {
            for (auto const local: closing | std::views::reverse)
                if (_uses != nullptr)
                    release(taken(local));
        };
        try
        {
            auto last = Any {};
            for (auto const child: expr.children)
            {
                release(last);
                last = run(child);
                if (auto const* const let = std::get_if<LetExpr>(&_tree.expr(child).kind))
                    if (std::ranges::find(block.cleanup, let->local, &LocalCleanup::local)
                        != block.cleanup.end())
                        closing.push_back(let->local);
            }
            close();
            return last;
        }
        catch (Break const&)
        {
            close();
            throw;
        }
        catch (Continue const&)
        {
            close();
            throw;
        }
        catch (Exit const&)
        {
            close();
            throw;
        }
    }

    Any walk(ExprId id, Expr const& expr, TryFinallyExpr const&)
    {
        // For an exit on its way out.
        auto const passed = [&](ExprId exit) {
            release(run(expr.children[1]));
            if (_uses != nullptr)
                releaseLocals(_uses->afterExit.at(exit), id, Mistake::NoAfterExit);
        };
        auto result = Any {};
        try
        {
            result = run(expr.children[0]);
        }
        catch (Break const& exit)
        {
            passed(exit.from);
            throw;
        }
        catch (Continue const& exit)
        {
            passed(exit.from);
            throw;
        }
        catch (Exit const& exit)
        {
            passed(exit.from);
            throw;
        }
        release(run(expr.children[1]));
        if (_uses != nullptr)
            releaseLocals(_uses->afterFinally, id, Mistake::NoAfterFinally);
        return result;
    }

    Any walk(ExprId id, Expr const& expr, LetRecExpr const& functions)
    {
        auto const name = functions.names.front().local;
        _itself = name;
        auto value = run(expr.children.front());
        if (_uses == nullptr)
            _locals.erase(name);
        if (_uses != nullptr && _uses->unusedFunctions.at(id).contains(name))
            drop(name, value);
        else
            give(name, std::move(value));
        return {};
    }

    Any walk(ExprId id, Expr const& expr, LetExpr const& let)
    {
        auto value = run(expr.children.front());
        if (_uses == nullptr)
            _locals.erase(let.local); // of the round before
        bind(id, let.local, std::move(value));
        return {};
    }

    Any walk(ExprId id, Expr const& expr, AssignExpr const& assign)
    {
        auto const local = std::get<LocalRef>(assign.target).local;
        auto value = run(expr.children.front());
        if (_uses != nullptr && _uses->replacing.contains(id))
        {
            auto const old = taken(local);
            if (_mistake != Mistake::NoReplacing)
                release(old);
        }
        bind(id, local, std::move(value));
        return {};
    }

    Any walk(ExprId, Expr const& expr, IfExpr const&)
    {
        return path(expr.children[number(run(expr.children[0])) == 1 ? 1 : 2]);
    }

    Any walk(ExprId id, Expr const& expr, AndExpr const&)
    {
        if (number(run(expr.children[0])) == 1)
            return path(expr.children[1]);
        skipped(id);
        return {};
    }

    Any walk(ExprId, Expr const& expr, MatchExpr const& match)
    {
        return arms(match.arms, expr.children.front(), run(expr.children.front()));
    }

    Any walk(ExprId id, Expr const& expr, TryWithExpr const& handled)
    {
        auto const waiting = _waiting.size();
        try
        {
            return run(expr.children.front());
        }
        catch (Exit const& exit)
        {
            if (exit.target != handled.number)
                throw;
            _waiting.resize(waiting);
            return arms(handled.arms, id, exit.value);
        }
    }

    Any walk(ExprId id, Expr const& expr, ExitWithExpr const& exit)
    {
        auto value = run(expr.children.front());
        leave(id);
        throw Exit { .from = id, .target = exit.target, .value = std::move(value) };
    }

    Any walk(ExprId id, Expr const&, BreakExpr const&)
    {
        leave(id);
        throw Break { id };
    }

    Any walk(ExprId id, Expr const&, ContinueExpr const&)
    {
        leave(id);
        throw Continue { id };
    }

    Any walk(ExprId id, Expr const& expr, WhileExpr const&)
    {
        while (number(run(expr.children[0])) == 1)
            if (!round(expr.children[1]))
                return {};
        skipped(id);
        return {};
    }

    Any walk(ExprId id, Expr const& expr, ForRangeExpr const& range)
    {
        auto const limits = operands(std::span { expr.children }.first(3));
        for (auto const each: std::views::iota(number(limits[0]), number(limits[2]) + 1))
        {
            _locals.insert_or_assign(range.local, Any { .number = each });
            if (!round(expr.children[3]))
                return {};
        }
        skipped(id);
        return {};
    }

    /// Goes through the elements of a tuple, since that is enough here.
    Any walk(ExprId id, Expr const& expr, ForListExpr const& list)
    {
        auto const all = run(expr.children[0]);
        if (!all.object || all.object->isFunction)
            throw Stop::Failed;
        _waiting.emplace_back(expr.children[0], all);
        auto isDone = true;
        for (auto const index: std::views::iota(std::size_t { 0 }, all.object->parts.size()))
        {
            alive(all);
            _locals.insert_or_assign(list.local, copy(all.object->parts[index]));
            isDone = round(expr.children[1]);
            if (!isDone)
                break;
        }
        _waiting.pop_back();
        release(all);
        if (isDone)
            skipped(id);
        return {};
    }

    Any walk(ExprId id, Expr const&, LambdaExpr const& lambda)
    {
        auto kept = std::vector<Any> {};
        auto const itself = std::exchange(_itself, std::nullopt);
        for (auto const index: std::views::iota(std::size_t { 0 }, lambda.captures.size()))
        {
            auto const local = lambda.captures[index];
            if (local == itself)
            {
                if (_uses != nullptr && _uses->captures.at(id)[index] != LocalUse::Itself)
                    throw Broken { "a function keeps itself" };
                kept.emplace_back();
                continue;
            }
            auto const moves =
                _uses != nullptr
                && (_uses->captures.at(id)[index] == LocalUse::Moves || _mistake == Mistake::CapturesMove);
            auto const found = _locals.find(local);
            if (found == _locals.end())
                throw Broken { "a local holds nothing" };
            kept.push_back(moves ? taken(local) : copy(found->second));
        }
        auto made = make(std::move(kept));
        made.object->isFunction = true;
        made.object->lambda = id;
        made.object->itself = itself;
        if (_mistake == Mistake::KeepsItself && itself)
            ++made.object->users;
        return made;
    }

    Any walk(ExprId, Expr const& expr, CallIndirectExpr const&)
    {
        auto const values = operands(expr.children);
        auto const& function = values.front();
        if (!function.object || !function.object->isFunction)
            throw Stop::Failed;
        alive(function);
        auto const& code = _tree.expr(function.object->lambda);
        auto const& lambda = std::get<LambdaExpr>(code.kind);
        auto locals = std::map<LocalId, Any> { { lambda.params.front().local, values.back() } };
        for (auto const index: std::views::iota(std::size_t { 0 }, lambda.captures.size()))
            locals.insert_or_assign(lambda.captures[index],
                                    copy(lambda.captures[index] == function.object->itself
                                             ? function
                                             : function.object->parts[index]));
        release(function);
        return this->function(code.children.front(), std::move(locals));
    }

    Tree const& _tree;
    LastUses const* _uses;
    Mistake _mistake;
    std::map<LocalId, Any> _locals;
    std::vector<std::pair<ExprId, Any>> _waiting;
    int64_t _objects = 0;
    int64_t _steps = 0;
    /// How many functions can call each other. The stack of a program has only 1 MB on Windows.
    static constexpr auto MostCalls = 12;
    int _depth = 0;
    std::optional<LocalId> _itself; ///< The name of the recursive function that comes next.
};

/// Writes random functions. They need not have right types: what makes no sense ends the program.
class Author
{
  public:
    Author(TestTree& test, uint32_t seed): _test { test }, _random { seed } {}

    ExprId expr(int depth)
    {
        if (depth <= 0)
            return small();
        auto const next = depth - 1;
        switch (upTo(20))
        {
            case 0:
            case 1:
            case 2: return tuple(next);
            case 3: return _test.add(IfExpr {}, _test.i64, { expr(next), expr(next), expr(next) });
            case 4:
            case 5: return _test.matchOf(expr(next), arms(next), _test.i64);
            case 6: return _test.add(AndExpr {}, _test.i64, { expr(next), expr(next) });
            case 7: return handled(next);
            case 17: return withFinally(next);
            case 8:
                if (_isLast)
                    return small();
                return _test.add(ExitWithExpr { .target = handler() }, _test.i64, { expr(next) });
            case 9: return lambda(next);
            case 10:
            case 11: return _test.add(CallIndirectExpr {}, _test.i64, { called(next), expr(next) });
            case 12:
                if (_loops > 0)
                    return upTo(2) == 0 ? _test.add(BreakExpr {}, _test.unit)
                                        : _test.add(ContinueExpr {}, _test.unit);
                return small();
            case 13: return small();
            case 18:
                return _test.add(IfExpr {},
                                 _test.i64,
                                 { expr(next), expr(next), _test.add(UnreachableExpr {}, _test.i64) });
            default: return block(next);
        }
    }

  private:
    uint32_t upTo(uint32_t end) { return static_cast<uint32_t>(_random() % end); }

    ExprId small()
    {
        if (!_names.empty() && upTo(4) != 0)
            return _test.local(_names[upTo(static_cast<uint32_t>(_names.size()))], _test.i64);
        return _test.integer(std::to_string(upTo(3)));
    }

    ExprId tuple(int depth) { return _test.add(TupleExpr {}, _test.i64, { expr(depth), expr(depth) }); }

    ExprId called(int depth) { return upTo(2) == 0 ? lambda(depth) : small(); }

    /// @return One of the handlers around it, or none, which leaves the function.
    std::optional<TryId> handler()
    {
        if (_handlers.empty() || upTo(3) == 0)
            return std::nullopt;
        return _handlers[upTo(static_cast<uint32_t>(_handlers.size()))];
    }

    std::vector<Arm> arms(int depth)
    {
        auto result = std::vector<Arm> {};
        auto const names = _names;
        for ([[maybe_unused]] auto const each: std::views::iota(uint32_t { 0 }, 1 + upTo(2)))
        {
            auto const left = _next++;
            auto const right = _next++;
            _names.insert(_names.end(), { left, right });
            auto const pattern = _test.pattern(
                TuplePattern {}, _test.i64, { _test.bind(left, _test.i64), _test.bind(right, _test.i64) });
            auto guard = std::optional<ExprId> {};
            if (upTo(2) == 0)
                guard = expr(depth - 1);
            result.push_back({ .pattern = pattern, .guard = guard, .body = expr(depth) });
            _names = names;
        }
        auto const other = _next++;
        _names.push_back(other);
        result.push_back({ .pattern = _test.bind(other, _test.i64), .guard = {}, .body = expr(depth) });
        _names = names;
        return result;
    }

    ExprId handled(int depth)
    {
        auto const number = TryId { _nextTry++ };
        _handlers.push_back(number);
        auto const body = expr(depth);
        _handlers.pop_back();
        return _test.add(
            TryWithExpr { .number = number, .catches = _test.i64, .arms = arms(depth) }, _test.i64, { body });
    }

    /// Nothing leaves the `finally` part.
    ExprId withFinally(int depth)
    {
        auto const body = expr(depth);
        auto const loops = std::exchange(_loops, 0);
        auto const handlers = std::exchange(_handlers, {});
        auto const isLast = std::exchange(_isLast, true);
        auto const last = expr(depth);
        _loops = loops;
        _handlers = handlers;
        _isLast = isLast;
        return _test.add(TryFinallyExpr {}, _test.i64, { body, last });
    }

    ExprId recursive(int depth)
    {
        auto const name = _next++;
        _names.push_back(name);
        _fixed.push_back(name);
        return _test.add(LetRecExpr { .names = { { .local = LocalId { name }, .name = "f" } } },
                         _test.unit,
                         { lambda(depth) });
    }

    ExprId lambda(int depth)
    {
        auto const isLast = std::exchange(_isLast, false);
        auto const names = std::exchange(_names, _fixed);
        auto const fixed = _fixed;
        auto const loops = std::exchange(_loops, 0);
        auto const handlers = std::exchange(_handlers, {});
        auto const param = _next++;
        _names.push_back(param);
        _fixed.push_back(param);
        auto const body = expr(depth);
        _names = names;
        _fixed = fixed;
        _loops = loops;
        _handlers = handlers;
        _isLast = isLast;
        auto captures = std::vector<LocalId> {};
        for (auto const name: used(body))
            if (std::ranges::find(fixed, static_cast<uint32_t>(name)) != fixed.end())
                captures.push_back(name);
        return _test.add(LambdaExpr { .params = { TestTree::param(param, _test.i64) },
                                      .captures = captures,
                                      .notChecked = {} },
                         _test.i64,
                         { body });
    }

    /// @return The locals that are used in an expression.
    [[nodiscard]] Locals used(ExprId id) const
    {
        auto const& expr = _test.tree.expr(id);
        auto result = Locals {};
        auto const add = [&](ExprId part) {
            result.merge(used(part));
        };
        if (auto const* const local = std::get_if<LocalExpr>(&expr.kind))
            result.insert(local->local);
        if (auto const* const inner = std::get_if<LambdaExpr>(&expr.kind))
            return { inner->captures.begin(), inner->captures.end() };
        std::ranges::for_each(expr.children, add);
        for (auto const& arm: armsOf(expr))
        {
            if (arm.guard)
                add(*arm.guard);
            add(arm.body);
        }
        return result;
    }

    ExprId statement(int depth)
    {
        switch (upTo(8))
        {
            case 0:
            case 1:
            case 2: {
                auto const value = expr(depth);
                auto const isMutable = upTo(2) == 0;
                auto const name = _next++;
                (isMutable ? _mutable : _fixed).push_back(name);
                _names.push_back(name);
                return _test.add(LetExpr { .local = LocalId { name }, .name = "x", .isMutable = isMutable },
                                 _test.unit,
                                 { value });
            }
            case 3:
                if (auto const known = changeable(); !known.empty())
                    return _test.add(AssignExpr { .target = LocalRef { LocalId {
                                                      known[upTo(static_cast<uint32_t>(known.size()))] } } },
                                     _test.unit,
                                     { expr(depth) });
                return expr(depth);
            case 4: return loop(depth);
            case 5: return recursive(depth);
            default: return expr(depth);
        }
    }

    /// @return The variables that can be changed here, which excludes those around a function value.
    [[nodiscard]] std::vector<uint32_t> changeable() const
    {
        auto result = std::vector<uint32_t> {};
        for (auto const name: _names)
            if (std::ranges::find(_mutable, name) != _mutable.end())
                result.push_back(name);
        return result;
    }

    ExprId loop(int depth)
    {
        auto const names = _names;
        auto const fixed = _fixed;
        auto const kind = upTo(3);
        auto const head = kind == 2 ? expr(depth) : tuple(depth);
        auto const local = _next++;
        if (kind != 2)
        {
            _names.push_back(local);
            _fixed.push_back(local);
        }
        ++_loops;
        auto const body = expr(depth);
        --_loops;
        _names = names;
        _fixed = fixed;
        if (kind == 2)
            return _test.add(WhileExpr {}, _test.unit, { head, body });
        if (kind == 1)
            return _test.add(
                ForListExpr { .local = LocalId { local }, .name = "x" }, _test.unit, { head, body });
        return _test.add(
            ForRangeExpr { .local = LocalId { local }, .name = "i" },
            _test.unit,
            { _test.integer("1"), _test.integer("1"), _test.integer(std::to_string(upTo(4))), body });
    }

    ExprId block(int depth)
    {
        auto const names = _names;
        auto const fixed = _fixed;
        auto children = std::vector<ExprId> {};
        auto cleanup = std::vector<LocalCleanup> {};
        for ([[maybe_unused]] auto const each: std::views::iota(uint32_t { 0 }, 1 + upTo(3)))
        {
            children.push_back(statement(depth));
            if (auto const* const let = std::get_if<LetExpr>(&_test.tree.expr(children.back()).kind);
                let != nullptr && !let->isMutable && upTo(3) == 0)
                cleanup.push_back({ .local = let->local, .close = BuiltinRef { "close" }, .when = {} });
        }
        children.push_back(expr(depth));
        _names = names;
        _fixed = fixed;
        return _test.block(std::move(children), std::move(cleanup));
    }

    TestTree& _test;
    std::mt19937 _random;
    uint32_t _next = 1;
    uint32_t _nextTry = 0;
    int _loops = 0;
    std::vector<uint32_t> _names;   ///< What can be used here.
    std::vector<uint32_t> _fixed;   ///< Those that a function value can keep.
    std::vector<uint32_t> _mutable; ///< All that can change.
    std::vector<TryId> _handlers;
    bool _isLast = false; ///< Whether this is in a `finally` part, which nothing leaves.
};

/// What came out of one random program.
struct Outcome
{
    std::string wrong;       ///< What is wrong with the counting; empty if nothing is.
    bool isFinished = false; ///< Whether it ran to its end.
};

Outcome outcomeOf(uint32_t seed, Mistake mistake, ValueEnd end)
{
    auto test = TestTree {};
    auto const body = Author { test, seed }.expr(6);
    auto const uses = findLastUses(test.tree, body, {}, {}, end);
    if (!uses)
        return { .wrong = "not supported" };

    auto expected = std::string {};
    try
    {
        expected = describe(Machine { test.tree, nullptr, Mistake::None }.function(body, {}));
    }
    catch (Stop const stop)
    {
        if (stop == Stop::TooLong)
            return {};
        expected = "failed";
    }

    auto machine = Machine { test.tree, &*uses, mistake };
    try
    {
        auto const value = machine.function(body, {});
        if (auto const found = describe(value); found != expected)
            return { .wrong = std::format("{} and not {}", found, expected) };
        machine.release(value);
    }
    catch (Stop const)
    {
        return { .wrong = expected == "failed" ? "" : "fails, but should not" };
    }
    catch (Broken const& broken)
    {
        return { .wrong = broken.what };
    }
    if (machine.objects() != 0)
        return { .wrong = std::format("{} objects are left over", machine.objects()) };
    return { .isFinished = true };
}

/// Runs random programs, of which none may count wrong.
void checkPrograms(uint32_t programs, ValueEnd end)
{
    auto finished = uint32_t { 0 };
    for (auto const seed: std::views::iota(uint32_t { 0 }, programs))
    {
        auto const outcome = outcomeOf(seed, Mistake::None, end);
        if (!outcome.wrong.empty())
            FAIL("program " << seed << ": " << outcome.wrong);
        finished += outcome.isFinished ? 1U : 0U;
    }
    // Otherwise the programs say little.
    CHECK(finished > programs / 4);
}

} // namespace

TEST_CASE("LastUses: random programs count right", "[codegen][counting]")
{
    checkPrograms(1'000, GENERATE(ValueEnd::WithLastUse, ValueEnd::WithItsName));
}

// Only if it is asked for by its name. Run it after a change of the pass, in a build without sanitizers.
TEST_CASE("LastUses: a million random programs count right", "[.long][codegen][counting]")
{
    checkPrograms(1'000'000, GENERATE(ValueEnd::WithLastUse, ValueEnd::WithItsName));
}

TEST_CASE("LastUses: matches in matches take no longer than others", "[codegen][counting]")
{
    // With two rounds for each, this would take 2^40 steps.
    auto test = TestTree {};
    auto body = test.local(1, test.i64);
    for ([[maybe_unused]] auto const each: std::views::iota(0, 40))
        body = test.matchOf(
            test.integer(), { { .pattern = test.any(test.i64), .guard = {}, .body = body } }, test.i64);
    CHECK(findLastUses(test.tree, body, { LocalId { 1 } }).has_value());
}

TEST_CASE("LastUses: the random programs find mistakes", "[codegen][counting]")
{
    auto const mistake = GENERATE(Mistake::MovesTwice,
                                  Mistake::NoStart,
                                  Mistake::NoSkip,
                                  Mistake::NoRefusal,
                                  Mistake::NoUnused,
                                  Mistake::NoLeftBehind,
                                  Mistake::NoAfterExit,
                                  Mistake::NoAfterFinally,
                                  Mistake::KeepsItself,
                                  Mistake::CapturesMove);
    CAPTURE(static_cast<int>(mistake));
    CHECK(std::ranges::any_of(std::views::iota(uint32_t { 0 }, uint32_t { 20'000 }), [&](uint32_t seed) {
        return !outcomeOf(seed, mistake, ValueEnd::WithLastUse).wrong.empty();
    }));
}

TEST_CASE("LastUses: the random programs find mistakes where names end", "[codegen][counting]")
{
    auto const mistake = GENERATE(Mistake::NoEnd, Mistake::NoExit, Mistake::NoReplacing);
    CAPTURE(static_cast<int>(mistake));
    CHECK(std::ranges::any_of(std::views::iota(uint32_t { 0 }, uint32_t { 20'000 }), [&](uint32_t seed) {
        return !outcomeOf(seed, mistake, ValueEnd::WithItsName).wrong.empty();
    }));
}

TEST_CASE("LastUses: with ValueEnd::WithItsName, a name has its value until it ends", "[codegen][counting]")
{
    auto test = TestTree {};
    auto const x = LocalId { 1 };
    auto const y = LocalId { 2 };

    SECTION("a block ends its names, and the last use only copies")
    {
        auto const use = test.local(2, test.str);
        auto const block = test.block({ test.let(2, test.text()), use, test.nothing() });
        auto const uses = findLastUses(test.tree, block, { x }, {}, ValueEnd::WithItsName);
        REQUIRE(uses.has_value());
        CHECK(uses->uses.at(use) == LocalUse::Copies);
        CHECK(uses->atStart.empty());
        CHECK(uses->atEnd == std::map<ExprId, Locals> { { block, { x, y } } });
    }

    SECTION("a tail call ends all names before it")
    {
        auto const argument = test.local(2, test.str);
        auto const call = test.add(CallIndirectExpr { .position = CallPosition::Tail },
                                   test.str,
                                   { test.local(1, test.str), argument });
        auto const block = test.block({ test.let(2, test.text()), call });
        auto const uses = findLastUses(test.tree, block, { x }, {}, ValueEnd::WithItsName);
        REQUIRE(uses.has_value());
        CHECK(uses->uses.at(argument) == LocalUse::Copies);
        CHECK(uses->atExit == std::map<ExprId, Locals> { { call, { x, y } } });
    }

    SECTION("a branch that fails ends nothing, so that a debugger can show it")
    {
        auto const failure = test.add(UnreachableExpr {}, test.unit);
        auto const body = test.add(IfExpr {}, test.unit, { test.flag(), test.local(1, test.unit), failure });
        auto const uses = findLastUses(test.tree, body, { x }, {}, ValueEnd::WithItsName);
        REQUIRE(uses.has_value());
        CHECK(uses->atStart.empty());
    }
}

TEST_CASE("LastUses: small functions, whose answer one can read", "[codegen][counting]")
{
    auto test = TestTree {};
    auto const x = LocalId { 1 };

    SECTION("the last use moves, and the others copy")
    {
        auto const first = test.local(1, test.str);
        auto const last = test.local(1, test.str);
        auto const uses = findLastUses(test.tree, test.add(TupleExpr {}, test.str, { first, last }), { x });
        REQUIRE(uses.has_value());
        CHECK(uses->uses.at(first) == LocalUse::Copies);
        CHECK(uses->uses.at(last) == LocalUse::Moves);
    }

    SECTION("a list that a function gets and that its result replaces is moved, so it can change in place")
    {
        auto const old = test.local(1, test.str);
        auto const assign = test.add(AssignExpr { .target = LocalRef { x } }, test.unit, { old });
        auto const uses = findLastUses(test.tree, test.block({ assign, test.local(1, test.str) }), { x });
        REQUIRE(uses.has_value());
        CHECK(uses->uses.at(old) == LocalUse::Moves);
        CHECK(uses->unused.empty());
    }

    SECTION("a branch releases what only the other one uses")
    {
        auto const other = test.nothing();
        auto const body = test.add(IfExpr {}, test.unit, { test.flag(), test.local(1, test.unit), other });
        auto const uses = findLastUses(test.tree, body, { x });
        REQUIRE(uses.has_value());
        CHECK(uses->atStart == std::map<ExprId, Locals> { { other, { x } } });
    }

    SECTION("what somebody else keeps is only copied")
    {
        auto const use = test.local(1, test.str);
        auto const uses = findLastUses(test.tree, use, {}, { x });
        REQUIRE(uses.has_value());
        CHECK(uses->uses.at(use) == LocalUse::Copies);
        CHECK(uses->atStart.empty());
    }

    SECTION("functions that call each other keep neither themselves nor the others")
    {
        auto const y = LocalId { 2 };
        auto const outside = LocalId { 3 };
        auto const lambda = [&](LocalId other) {
            return test.add(
                LambdaExpr { .params = {}, .captures = { other, outside } }, test.unit, { test.nothing() });
        };
        auto const first = lambda(y);
        auto const second = lambda(x);
        auto const both =
            test.add(LetRecExpr { .names = { { .local = x, .name = "f" }, { .local = y, .name = "g" } } },
                     test.unit,
                     { first, second });
        auto const uses = findLastUses(test.tree, test.block({ both, test.local(1, test.str) }), { outside });
        REQUIRE(uses.has_value());
        CHECK(uses->captures.at(first) == std::vector { LocalUse::Itself, LocalUse::Copies });
        CHECK(uses->captures.at(second) == std::vector { LocalUse::Itself, LocalUse::Moves });
        CHECK(uses->unusedFunctions.at(both) == Locals { y });
    }

    SECTION("a value that is lent to be changed leaves its local until it comes back")
    {
        // As the call `f (mut x)` is lowered: only the finally part gives `x` a value again.
        auto const given = test.local(1, test.str);
        auto const back =
            test.add(AssignExpr { .target = LocalRef { x } }, test.unit, { test.local(2, test.str) });
        auto const call = test.add(TryFinallyExpr {}, test.unit, { test.nothing(), back });
        auto const uses =
            findLastUses(test.tree, test.block({ test.let(2, given), call, test.local(1, test.str) }), { x });
        REQUIRE(uses.has_value());
        CHECK(uses->uses.at(given) == LocalUse::Moves);
        CHECK(uses->unused.empty());
    }

    SECTION("a check in a finally part does not end what the block around it closes")
    {
        // let x = …; try … finally (if … then () else fail); and then the block closes x
        auto const fine = test.nothing();
        auto const check =
            test.add(IfExpr {}, test.unit, { test.flag(), fine, test.add(UnreachableExpr {}, test.unit) });
        auto const guarded = test.add(TryFinallyExpr {}, test.unit, { test.nothing(), check });
        auto const body = test.block({ test.let(1, test.text()), guarded },
                                     { { .local = x, .close = BuiltinRef { "close" }, .when = {} } });
        auto const uses = findLastUses(test.tree, body, {});
        REQUIRE(uses.has_value());
        CHECK(uses->atStart.empty());
        CHECK(uses->afterFinally.empty());
    }

    SECTION("a sequence that nobody goes on with holds what it would use")
    {
        auto const yield = test.add(YieldExpr {}, test.unit, { test.nothing() });
        auto const body = test.block({ test.let(2, test.text()), yield, test.local(2, test.str) });
        auto const seq = test.add(SeqExpr { .captures = {} }, test.seq(test.unit), { body });
        auto const uses = findLastUses(test.tree, seq, {});
        REQUIRE(uses.has_value());
        CHECK(uses->whenAbandoned.at(yield).locals == Locals { LocalId { 2 } });
        CHECK(uses->whenAbandoned.at(yield).operands.empty());
    }
}
