// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <iterator>
#include <ranges>
#include <set>
#include <unordered_map>
#include <utility>

#include "ValidatorParts.hpp"
#include "ValidatorRoles.hpp"

namespace endo::typedtree::validation
{

namespace
{
    // {{{ what the walk keeps track of

    /// A local of the function or `main` being checked.
    struct LocalInfo
    {
        TypeId type {};
        bool isMutable {};
        bool isInScope {};
        std::size_t body {};         ///< The body it was bound in; an index into the bodies.
        std::optional<ExprId> owner; ///< The block that can close it.
        std::size_t position {};     ///< Its place in the order of binding.
    };

    /// What binds a local.
    struct Binder
    {
        ExprId where {};             ///< The expression that binds it, for messages.
        std::size_t body = 0;        ///< The body it stands in; an index into the bodies.
        std::optional<ExprId> owner; ///< The block that can close the local.
        bool isMutable = false;      ///< Whether the local can be assigned to.
    };

    /// A body with captures of its own: of a function, `main`, a lambda, a `lazy` or a `seq`.
    struct Body
    {
        std::unordered_map<LocalId, bool> captures; ///< Whether each captured local was used so far.
        std::string_view withoutCommands; ///< What it is, if no `command` may stand in it; otherwise empty.
    };

    /// The parts of a `tryWith`.
    enum class TryPart : uint8_t
    {
        Handlers,
        Body,
    };

    /// A `tryWith` of the function being checked.
    struct TryInfo
    {
        TypeId catches {};
        std::size_t barrier {}; ///< The barrier around it.
        TryPart part;           ///< Where the walk is; only its body can exit to it.
    };

    /// A function, `main` or a lambda: what `exitWith` can refer to.
    struct Frame
    {
        std::optional<TypeId> result; ///< Its result type; empty for `main`.
        std::size_t barrier {};       ///< The barrier around its body.
        std::unordered_map<TryId, TryInfo> tries;
    };

    /// Where an expression stands.
    struct Context
    {
        std::span<Generic const> generics; ///< What type variables stand for.
        std::size_t body = 0;              ///< Index into the bodies.
        std::size_t frame = 0;             ///< Index into the frames.
        std::size_t barrier = 0;           ///< Index into the barriers: the innermost.
        TailPosition tail = TailPosition::Never;
        bool isInLoop = false;          ///< Whether `break` and `continue` have a loop to refer to.
        bool isRepeated = false;        ///< Whether it can be evaluated several times.
        bool hasCleanup = false;        ///< Whether leaving the function runs cleanup.
        bool canYield = false;          ///< Whether `yield` may stand here.
        std::optional<ExprId> block;    ///< The parent, if it is a block.
        std::optional<TypeId> sequence; ///< The type of the `seq` whose body this is in.
        /// What this computes something for that outlives the command, as a message names it.
        std::optional<std::string> outliving;
    };

    /// An expression whose children are being visited.
    struct Visit
    {
        ExprId id {};
        Context context;
        std::vector<Slot> slots;
        std::size_t next = 0;               ///< The next slot to visit.
        std::size_t boundBefore = 0;        ///< How many locals were in scope before.
        std::size_t initialisedBefore = 0;  ///< How many values were initialised before the current slot.
        std::size_t deferredBody = 0;       ///< Index into the bodies: that of a lambda, `lazy` or `seq`.
        std::size_t completing = 0;         ///< How many of the Evaluation::OneOf children can complete.
        std::size_t alternatives = 0;       ///< How many of those there are.
        std::vector<BindingId> initialised; ///< The values that the last completing one of them initialises.
        bool completes = true;              ///< Whether the certain children can all complete.
    };

    // }}}

    /// Walks through one function or `main`.
    class BodyChecker
    {
      public:
        /// @param facts The tree, and where errors go.
        /// @param function The function to check; empty for `main`.
        BodyChecker(Facts& facts, std::optional<BindingId> function):
            _facts { facts }, _tree { facts.tree() }, _function { function }
        {
        }

        void checkFunction(Binding const& binding, Function const& function)
        {
            auto const signature = _facts.signatureOf(binding.type, function.params.size());
            enterFrame(signature ? signature->result : _tree.expr(function.body).type);
            for (auto const& param: function.params)
                bind(param.local, param.type, { .where = function.body });
            walk(function.body,
                 { .generics = binding.generics,
                   .tail = TailPosition::Always,
                   .outliving = _function ? ifOutliving(*_function) : std::nullopt });
        }

        void checkMain()
        {
            for (auto const index:
                 std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(_tree.bindings().size())))
                if (isValue(BindingId { index }))
                    _uninitialised.insert(BindingId { index });
            enterFrame(std::nullopt);
            if (_tree.kind() == FileKind::Module)
                _bodies.back().withoutCommands = "the top-level code of a module";
            for (auto const statement: _tree.main().statements)
                walk(statement, { .generics = {} });

            for (auto const index:
                 std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(_tree.bindings().size())))
                if (auto const id = BindingId { index }; isValue(id) && !_initialisedAnywhere.contains(id))
                    _facts.report(std::nullopt,
                                  std::format("'{}' is never initialised", _tree.binding(id).name));
        }

      private:
        void report(ExprId where, std::string message) { _facts.report(where, std::move(message)); }

        [[nodiscard]] bool isValue(BindingId id) const
        {
            return std::holds_alternative<Value>(_tree.binding(id).definition);
        }

        void enterFrame(std::optional<TypeId> result)
        {
            _bodies.emplace_back();
            _barriers.emplace_back();
            _frames.push_back({ .result = result, .barrier = _barriers.size() - 1, .tries = {} });
        }

        // {{{ walking

        /// Visits an expression and everything in it, without recursion.
        void walk(ExprId root, Context const& context)
        {
            auto visits = std::vector<Visit> {};
            visits.push_back(enter(root, context));
            while (true)
            {
                auto& visit = visits.back();
                if (visit.next < visit.slots.size())
                {
                    auto const slot = visit.slots[visit.next++];
                    auto const inner = enterSlot(visit, slot);
                    visits.push_back(enter(slot.expr, inner));
                    continue;
                }
                auto const completes = leave(visit);
                visits.pop_back();
                if (visits.empty())
                {
                    unbindAfter(0);
                    return;
                }
                leaveSlot(visits.back(), completes);
            }
        }

        /// Starts to visit an expression.
        Visit enter(ExprId id, Context const& context)
        {
            auto const& expr = _tree.expr(id);
            auto visit = Visit {
                .id = id,
                .context = context,
                .slots = slotsOf(expr),
                .boundBefore = _bound.size(),
                .initialised = {},
            };
            checkNode(_facts, id, context.generics);
            std::visit([&](auto const& node) { enterNode(node, id, expr, context); }, expr.kind);
            return visit;
        }

        /// Prepares for a child.
        /// @return Where the child stands.
        Context enterSlot(Visit& visit, Slot const& slot)
        {
            auto const& expr = _tree.expr(visit.id);
            auto const& rule = ruleOf(slot.role);
            auto inner = visit.context;
            visit.initialisedBefore = _initialised.size();
            inner.block =
                std::holds_alternative<BlockExpr>(expr.kind) ? std::optional { visit.id } : std::nullopt;
            inner.tail = tailOf(rule.tail, visit.context);
            if (rule.loop != LoopRule::Keep)
                inner.isInLoop = rule.loop == LoopRule::Enter;
            if (slot.role == Role::LoopBody || std::holds_alternative<WhileExpr>(expr.kind))
                inner.isRepeated = true;
            if (rule.unwind != UnwindRule::Keep)
                inner.hasCleanup = rule.unwind == UnwindRule::Cleanup;
            if (rule.yield != YieldRule::Keep)
                inner.canYield = rule.yield == YieldRule::Allow;
            if (!rule.barrier.empty())
            {
                _barriers.push_back(rule.barrier);
                inner.barrier = _barriers.size() - 1;
            }
            if (slot.firstOf)
                bindPattern(*slot.firstOf, visit, expr);
            if (rule.evaluation == Evaluation::Deferred)
            {
                enterDeferred(expr, inner, visit.id);
                visit.deferredBody = inner.body;
            }
            if (slot.role == Role::LoopBody)
                bindLoopVariable(expr, inner, visit.id);
            if (slot.role == Role::TryBody)
                setInBody(expr, visit.context, TryPart::Body);
            if (auto const* init = std::get_if<InitTopLevelExpr>(&expr.kind);
                init && _tree.contains(init->binding))
                inner.generics = _tree.binding(init->binding).generics;
            if (auto outliving = outlivingOf(expr, visit.next - 1))
                inner.outliving = std::move(outliving);
            return inner;
        }

        /// @return What the child at @p position is kept as when the command has ended; empty if it is not.
        [[nodiscard]] std::optional<std::string> outlivingOf(Expr const& expr, std::size_t position) const
        {
            if (auto const* init = std::get_if<InitTopLevelExpr>(&expr.kind))
                return _tree.contains(init->binding) ? ifOutliving(init->binding) : std::nullopt;
            if (auto const* assign = std::get_if<AssignExpr>(&expr.kind))
            {
                if (auto const* import = std::get_if<ImportRef>(&assign->target))
                    return std::format("'{}'", _facts.describe(Target { *import }));
                auto const* const topLevel = std::get_if<TopLevelRef>(&assign->target);
                return topLevel && _tree.contains(topLevel->binding) ? ifOutliving(topLevel->binding)
                                                                     : std::nullopt;
            }
            auto const* const call = std::get_if<CallDirectExpr>(&expr.kind);
            if (call && call->target == Target { BuiltinRef { "Prompt.setFunction" } } && position == 1)
                return std::string { "a function of the shell" };
            return std::nullopt;
        }

        /// Cleans up after the child visited last.
        /// @param completes Whether the child can complete.
        void leaveSlot(Visit& visit, bool completes)
        {
            auto const role = visit.slots[visit.next - 1].role;
            auto const& rule = ruleOf(role);
            auto const& expr = _tree.expr(visit.id);
            if (rule.scope == ScopeRule::Close)
                unbindAfter(visit.boundBefore);
            if (role == Role::TryBody)
                setInBody(expr, visit.context, TryPart::Handlers);
            if (rule.evaluation == Evaluation::Deferred)
                reportUnusedCaptures(visit.deferredBody, visit.id);
            if (rule.evaluation == Evaluation::Certain)
            {
                visit.completes = visit.completes && completes;
                return;
            }
            // What such a child initialises is not known to be initialised after it.
            auto initialised = takeBackInitialised(visit.initialisedBefore);
            if (rule.evaluation != Evaluation::OneOf)
                return;
            ++visit.alternatives;
            if (completes)
            {
                ++visit.completing;
                visit.initialised = std::move(initialised);
            }
        }

        /// Ends the visit of an expression whose children were all visited.
        /// @return Whether the expression can complete.
        bool leave(Visit& visit)
        {
            // If only one alternative goes on to what follows, what it initialised is initialised there.
            if (visit.completing == 1)
                std::ranges::for_each(visit.initialised, [&](BindingId id) { setInitialised(id); });
            auto const& expr = _tree.expr(visit.id);
            auto const completes = std::visit(
                [&](auto const& node) { return leaveNode(node, visit.id, expr, visit.context); }, expr.kind);
            if (std::holds_alternative<BlockExpr>(expr.kind))
                unbindAfter(visit.boundBefore);
            return completes && visit.completes && (visit.alternatives == 0 || visit.completing > 0);
        }

        [[nodiscard]] TailPosition tailOf(TailRule rule, Context const& parent) const
        {
            switch (rule)
            {
                case TailRule::Never: return TailPosition::Never;
                case TailRule::Inherit: return parent.tail;
                case TailRule::Weaken: return std::min(parent.tail, TailPosition::Possible);
                case TailRule::FromExit:
                    // `main` has no result that a call could give.
                    return parent.hasCleanup || !_frames[parent.frame].result ? TailPosition::Never
                                                                              : TailPosition::Possible;
                case TailRule::Always: return TailPosition::Always;
            }
            return TailPosition::Never;
        }

        // }}}
        // {{{ before the children

        /// Most kinds have no rules about where they stand.
        void enterNode(auto const& /*node*/, ExprId /*id*/, Expr const& /*expr*/, Context const& /*context*/)
        {
        }

        void enterNode(LocalExpr const& node, ExprId id, Expr const& expr, Context const& context)
        {
            auto const* const local = useLocal(node.local, context, id);
            if (local && local->type != expr.type)
                report(id,
                       std::format("local {} has type {}, but is used as {}",
                                   std::to_underlying(node.local),
                                   _facts.describe(local->type),
                                   _facts.describe(expr.type)));
        }

        void enterNode(TopLevelExpr const& node, ExprId id, Expr const& /*expr*/, Context const& context)
        {
            useTarget(node.target, id, context);
        }

        void enterNode(PartialExpr const& node, ExprId id, Expr const& /*expr*/, Context const& context)
        {
            useTarget(node.target, id, context);
        }

        void enterNode(CallDirectExpr const& node, ExprId id, Expr const& /*expr*/, Context const& context)
        {
            useTarget(node.target, id, context);
            auto const isKnown = !isUnknownBinding(node.target);
            checkTail(node.position,
                      context,
                      isKnown ? std::format("a call of '{}'", _facts.describe(node.target)) : "a call",
                      id);
        }

        void enterNode(CallIndirectExpr const& node, ExprId id, Expr const& /*expr*/, Context const& context)
        {
            checkTail(node.position, context, "an indirect call", id);
        }

        void enterNode(LambdaExpr const& node, ExprId id, Expr const& /*expr*/, Context const& context)
        {
            capture(node.captures, id, context);
        }

        void enterNode(LazyExpr const& node, ExprId id, Expr const& /*expr*/, Context const& context)
        {
            capture(node.captures, id, context);
        }

        void enterNode(SeqExpr const& node, ExprId id, Expr const& /*expr*/, Context const& context)
        {
            capture(node.captures, id, context);
        }

        void enterNode(LetExpr const& /*node*/, ExprId id, Expr const& expr, Context const& context)
        {
            requireBlock(id, expr, context);
        }

        void enterNode(LetRecExpr const& node, ExprId id, Expr const& expr, Context const& context)
        {
            requireBlock(id, expr, context);
            for (auto const index: std::views::iota(std::size_t { 0 }, node.names.size()))
                bind(node.names[index].local,
                     _tree.expr(expr.children[index]).type,
                     { .where = id, .body = context.body });
        }

        void enterNode(BlockExpr const& node, ExprId id, Expr const& /*expr*/, Context const& context)
        {
            // An early exit can close a local at any place in the block, so its closing function is used
            // here.
            for (auto const& entry: node.cleanup)
                useTarget(entry.close, id, context);
        }

        void enterNode(InitTopLevelExpr const& node, ExprId id, Expr const& /*expr*/, Context const& context)
        {
            if (_function || context.body != 0)
            {
                report(id, "initTopLevel stands outside main");
                return;
            }
            if (context.isRepeated)
                report(id, "initTopLevel stands in a loop");
            if (_tree.contains(node.binding) && isValue(node.binding)
                && !_initialisedAnywhere.insert(node.binding).second)
                report(id, std::format("'{}' is initialised twice", _tree.binding(node.binding).name));
        }

        void enterNode(AssignExpr const& node, ExprId id, Expr const& expr, Context const& context)
        {
            if (auto const* topLevel = std::get_if<TopLevelRef>(&node.target))
            {
                useTarget(*topLevel, id, context);
                return;
            }
            // What an earlier session made is there already.
            if (std::holds_alternative<ImportRef>(node.target))
                return;
            auto const local = std::get<LocalRef>(node.target).local;
            auto const* const info = useLocal(local, context, id);
            if (!info)
                return;
            if (!info->isMutable)
            {
                report(id, std::format("local {} is not mutable", std::to_underlying(local)));
                return;
            }
            _facts.expectType(_tree.expr(expr.children[0]).type,
                              { .type = info->type, .arguments = std::nullopt },
                              "child 1 of assign",
                              id);
        }

        void enterNode(BreakExpr const& /*node*/, ExprId id, Expr const& expr, Context const& context)
        {
            requireLoop(id, expr, context);
        }

        void enterNode(ContinueExpr const& /*node*/, ExprId id, Expr const& expr, Context const& context)
        {
            requireLoop(id, expr, context);
        }

        void enterNode(YieldExpr const& /*node*/, ExprId id, Expr const& expr, Context const& context)
        {
            if (auto const element = requireSequence(id, expr, context))
                _facts.expectType(_tree.expr(expr.children[0]).type,
                                  { .type = *element, .arguments = std::nullopt },
                                  "child 1 of yield",
                                  id);
        }

        void enterNode(YieldAllExpr const& /*node*/, ExprId id, Expr const& expr, Context const& context)
        {
            auto const element = requireSequence(id, expr, context);
            if (!element)
                return;
            auto const type = _tree.expr(expr.children[0]).type;
            auto const* const list = _facts.as<ListType>(type);
            auto const* const sequence = _facts.as<SeqType>(type);
            if (!(list && list->element == *element) && !(sequence && sequence->element == *element))
                _facts.reportKind(type,
                                  std::format("a seq or list of {}", _facts.describe(*element)),
                                  "child 1 of yieldAll",
                                  id);
        }

        void enterNode(TryWithExpr const& node, ExprId id, Expr const& /*expr*/, Context const& context)
        {
            auto const info =
                TryInfo { .catches = node.catches, .barrier = context.barrier, .part = TryPart::Handlers };
            if (!_frames[context.frame].tries.try_emplace(node.number, info).second)
                report(id,
                       std::format("the number of (try {}) is used twice", std::to_underlying(node.number)));
        }

        void enterNode(CommandExpr const& node, ExprId id, Expr const& /*expr*/, Context const& context)
        {
            if (auto const place = _bodies[context.body].withoutCommands; !place.empty())
                report(id, std::format("command stands in {}", place));
            else if (node.placement == CommandPlacement::Background
                     && (_function || context.body != 0 || _tree.kind() != FileKind::Session))
                report(id, "a command in the background stands outside the main of a session");
        }

        void enterNode(ExitWithExpr const& node, ExprId id, Expr const& expr, Context const& context)
        {
            auto const& value = _tree.expr(expr.children[0]);
            constexpr auto Name = std::string_view { "child 1 of exitWith" };
            if (!_facts.as<OptionType>(value.type) && !_facts.as<ResultType>(value.type))
            {
                _facts.reportKind(value.type, "an option or a result", Name, id);
                return;
            }
            if (auto const* built = std::get_if<CaseExpr>(&value.kind);
                built && (built->name == "Some" || built->name == "Ok"))
                report(id, std::format("exitWith leaves with a '{}'", built->name));

            auto const& frame = _frames[context.frame];
            auto barrier = frame.barrier;
            auto expected = frame.result;
            if (node.target)
            {
                auto const target = frame.tries.find(*node.target);
                if (target == frame.tries.end() || target->second.part != TryPart::Body)
                {
                    report(id, std::format("unknown target (try {})", std::to_underlying(*node.target)));
                    return;
                }
                barrier = target->second.barrier;
                expected = target->second.catches;
            }
            if (context.barrier != barrier)
            {
                report(id, std::format("exitWith leaves {}", _barriers[context.barrier]));
                return;
            }
            if (expected)
                _facts.expectType(value.type, { .type = *expected, .arguments = std::nullopt }, Name, id);
        }

        // }}}
        // {{{ after the children

        /// @return Whether the expression completes if its children do.
        bool leaveNode(auto const& /*node*/, ExprId /*id*/, Expr const& /*expr*/, Context const& /*context*/)
        {
            return true;
        }

        bool leaveNode(BreakExpr const& /*node*/,
                       ExprId /*id*/,
                       Expr const& /*expr*/,
                       Context const& /*context*/)
        {
            return false;
        }

        bool leaveNode(ContinueExpr const& /*node*/,
                       ExprId /*id*/,
                       Expr const& /*expr*/,
                       Context const& /*context*/)
        {
            return false;
        }

        bool leaveNode(ExitWithExpr const& /*node*/,
                       ExprId /*id*/,
                       Expr const& /*expr*/,
                       Context const& /*context*/)
        {
            return false;
        }

        bool leaveNode(UnreachableExpr const& /*node*/,
                       ExprId /*id*/,
                       Expr const& /*expr*/,
                       Context const& /*context*/)
        {
            return false;
        }

        bool leaveNode(LetExpr const& node, ExprId id, Expr const& expr, Context const& context)
        {
            bind(node.local,
                 _tree.expr(expr.children[0]).type,
                 { .where = id, .body = context.body, .owner = context.block, .isMutable = node.isMutable });
            return true;
        }

        bool leaveNode(InitTopLevelExpr const& node, ExprId id, Expr const& /*expr*/, Context const& context)
        {
            if (_function || context.body != 0 || !_tree.contains(node.binding) || !isValue(node.binding))
                return true;
            setInitialised(node.binding);
            // From here on the end of `main`, however it is reached, closes the value.
            for (auto const& [closed, close, when]: _tree.main().cleanup)
                if (closed == node.binding)
                    useTarget(close, id, context);
            return true;
        }

        bool leaveNode(BlockExpr const& node, ExprId id, Expr const& /*expr*/, Context const& /*context*/)
        {
            auto last = std::optional<std::size_t> {};
            for (auto const& [closed, close, when]: node.cleanup)
            {
                auto const local = _locals.find(closed);
                if (local == _locals.end() || !local->second.isInScope || local->second.owner != id)
                {
                    report(id,
                           std::format("block closes local {}, which it does not bind",
                                       std::to_underlying(closed)));
                    continue;
                }
                if (last && *last >= local->second.position)
                    report(id, "the cleanup of block is not in the order of binding");
                last = local->second.position;
                if (_facts.resolve(close, id))
                    _facts.checkCloses(local->second.type, close, id);
                if (!when)
                    continue;
                auto const flag = _locals.find(*when);
                if (flag == _locals.end() || !flag->second.isInScope || flag->second.owner != id
                    || flag->second.position > local->second.position || !flag->second.isMutable
                    || _tree.types()[flag->second.type] != Type { PrimitiveType { Primitive::Bool } })
                    report(id,
                           std::format(
                               "block closes local {} only if local {} is true, but that is no 'bool' that "
                               "can change and is bound in front of it",
                               std::to_underlying(closed),
                               std::to_underlying(*when)));
            }
            return true;
        }

        // }}}
        // {{{ rules about the place

        void requireBlock(ExprId id, Expr const& expr, Context const& context)
        {
            if (!context.block)
                report(id, std::format("{} stands outside a block", nodeInfo(expr.kind).name));
        }

        void requireLoop(ExprId id, Expr const& expr, Context const& context)
        {
            if (!context.isInLoop)
                report(id, std::format("{} stands outside a loop", nodeInfo(expr.kind).name));
        }

        /// @return The type of the elements of the `seq` around an expression, or empty.
        std::optional<TypeId> requireSequence(ExprId id, Expr const& expr, Context const& context)
        {
            if (!context.sequence)
            {
                report(id, std::format("{} stands outside a seq", nodeInfo(expr.kind).name));
                return std::nullopt;
            }
            if (!context.canYield)
                report(
                    id,
                    std::format("{} stands in a part of a seq where it may not", nodeInfo(expr.kind).name));
            auto const* const sequence = _facts.as<SeqType>(*context.sequence);
            return sequence ? std::optional { sequence->element } : std::nullopt;
        }

        void checkTail(CallPosition position, Context const& context, std::string_view call, ExprId id)
        {
            if (position == CallPosition::Tail && context.tail == TailPosition::Never)
                report(id, std::format("{} cannot be a tail call here", call));
            if (position == CallPosition::Inner && context.tail == TailPosition::Always)
                report(id, std::format("{} is a tail call but not marked as one", call));
        }

        void setInBody(Expr const& expr, Context const& context, TryPart part)
        {
            _frames[context.frame].tries.at(std::get<TryWithExpr>(expr.kind).number).part = part;
        }

        // }}}
        // {{{ locals

        void bind(LocalId local, TypeId type, Binder const& binder)
        {
            auto const info = LocalInfo {
                .type = type,
                .isMutable = binder.isMutable,
                .isInScope = true,
                .body = binder.body,
                .owner = binder.owner,
                .position = _locals.size(),
            };
            if (_locals.try_emplace(local, info).second)
                _bound.push_back(local);
            else
                report(binder.where, std::format("local {} is bound twice", std::to_underlying(local)));
        }

        /// Ends the scope of all locals but the first ones.
        void unbindAfter(std::size_t count)
        {
            for (auto const local: _bound | std::views::drop(count))
                _locals.at(local).isInScope = false;
            _bound.resize(std::min(count, _bound.size()));
        }

        void bindPattern(Arm const& arm, Visit const& visit, Expr const& expr)
        {
            auto const* const tryWith = std::get_if<TryWithExpr>(&expr.kind);
            auto const matched = tryWith ? tryWith->catches : _tree.expr(expr.children[0]).type;
            auto const locals = checkPattern(_facts, arm.pattern, matched, visit.context.generics, visit.id);
            for (auto const& [local, type]: locals)
                bind(local, type, { .where = visit.id, .body = visit.context.body, .owner = arm.body });
        }

        void bindLoopVariable(Expr const& expr, Context const& context, ExprId id)
        {
            auto const over = _tree.expr(expr.children[0]).type;
            auto const bindAs = [&](LocalId local, TypeId type) {
                bind(local, type, { .where = id, .body = context.body });
            };
            if (auto const* range = std::get_if<ForRangeExpr>(&expr.kind))
            {
                bindAs(range->local, over);
                // If it is no list or sequence, checkNode() says so.
            }
            else if (auto const* forList = std::get_if<ForListExpr>(&expr.kind))
            {
                auto const* const list = _facts.as<ListType>(over);
                bindAs(forList->local, list ? list->element : over);
            }
            else if (auto const* forSeq = std::get_if<ForSeqExpr>(&expr.kind))
            {
                auto const* const sequence = _facts.as<SeqType>(over);
                bindAs(forSeq->local, sequence ? sequence->element : over);
            }
        }

        /// Finds a local and notes that the body uses it.
        /// @return The local, or null, with an error, if it cannot be used here.
        LocalInfo const* useLocal(LocalId local, Context const& context, ExprId where)
        {
            auto const number = std::to_underlying(local);
            auto const found = _locals.find(local);
            if (found == _locals.end() || !found->second.isInScope)
            {
                report(where, std::format("unknown local {}", number));
                return nullptr;
            }
            if (found->second.body != context.body)
            {
                auto& captures = _bodies[context.body].captures;
                auto const captured = captures.find(local);
                if (captured == captures.end())
                {
                    report(where, std::format("local {} is not captured", number));
                    return nullptr;
                }
                captured->second = true;
            }
            return &found->second;
        }

        /// Checks captures where they are taken: in the body around the lambda, `lazy` or `seq`. What that
        /// body does not bind itself, it must capture in turn, so each body needs to look only at its own
        /// list.
        void capture(std::vector<LocalId> const& captures, ExprId id, Context const& context)
        {
            auto seen = std::set<LocalId> {};
            for (auto const local: captures)
            {
                auto const number = std::to_underlying(local);
                if (!seen.insert(local).second)
                    report(id, std::format("local {} is captured twice", number));
                else if (auto const* info = useLocal(local, context, id); info && info->isMutable)
                    report(id, std::format("local {} is mutable and cannot be captured", number));
            }
        }

        /// Starts the body of a lambda, `lazy` or `seq`.
        void enterDeferred(Expr const& expr, Context& inner, ExprId id)
        {
            auto body = Body {};
            auto const take = [&](std::vector<LocalId> const& captures) {
                for (auto const local: captures)
                    if (auto const found = _locals.find(local);
                        found != _locals.end() && found->second.isInScope)
                        body.captures.try_emplace(local, false);
            };
            auto const* const lambda = std::get_if<LambdaExpr>(&expr.kind);
            if (lambda)
            {
                take(lambda->captures);
            }
            else if (auto const* lazy = std::get_if<LazyExpr>(&expr.kind))
            {
                take(lazy->captures);
                body.withoutCommands = "a lazy";
            }
            else if (auto const* sequence = std::get_if<SeqExpr>(&expr.kind))
            {
                take(sequence->captures);
                body.withoutCommands = "a seq";
            }

            if (lambda)
            {
                auto const signature = _facts.signatureOf(expr.type, lambda->params.size());
                enterFrame(signature ? signature->result : _tree.expr(expr.children[0]).type);
                inner.frame = _frames.size() - 1;
                inner.barrier = _frames.back().barrier;
                _bodies.back() = std::move(body);
            }
            else
            {
                _bodies.push_back(std::move(body));
            }
            inner.body = _bodies.size() - 1;
            inner.sequence =
                std::holds_alternative<SeqExpr>(expr.kind) ? std::optional { expr.type } : std::nullopt;
            if (lambda)
                for (auto const& param: lambda->params)
                    bind(param.local, param.type, { .where = id, .body = inner.body });
        }

        void reportUnusedCaptures(std::size_t body, ExprId id)
        {
            auto unused = std::set<LocalId> {};
            for (auto const& [local, isUsed]: _bodies[body].captures)
                if (!isUsed)
                    unused.insert(local);
            for (auto const local: unused)
                report(id, std::format("local {} is captured but not used", std::to_underlying(local)));
        }

        // }}}
        // {{{ top-level bindings

        /// @return Whether a target is a binding that does not exist. checkNode() reports that.
        [[nodiscard]] bool isUnknownBinding(Target const& target) const
        {
            auto const* const topLevel = std::get_if<TopLevelRef>(&target);
            return topLevel && !_tree.contains(topLevel->binding);
        }

        /// @return The binding as a message names it, if it outlives its command; otherwise empty.
        [[nodiscard]] std::optional<std::string> ifOutliving(BindingId id) const
        {
            auto const& binding = _tree.binding(id);
            return binding.outlivesCommand ? std::optional { std::format("'{}'", binding.name) }
                                           : std::nullopt;
        }

        /// Checks that a function or value is defined, and in `main` initialised, where it is used, and that
        /// it lives as long as what it is used for.
        void useTarget(Target const& target, ExprId where, Context const& context)
        {
            auto const* const topLevel = std::get_if<TopLevelRef>(&target);
            if (!topLevel || !_tree.contains(topLevel->binding))
                return;
            auto const used = topLevel->binding;
            auto const& name = _tree.binding(used).name;
            if (context.outliving && !_tree.binding(used).outlivesCommand)
                report(where,
                       std::format("{} outlives its command, but uses '{}', which does not",
                                   *context.outliving,
                                   name));
            if (_function)
            {
                if (used > *_function && !isInGroupOf(*_function, used))
                    report(where, std::format("'{}' is used before its definition", name));
            }
            else if (_uninitialised.contains(used))
            {
                report(where, std::format("'{}' is used before it is initialised", name));
            }
            else if (!isValue(used) && !_uninitialised.empty() && *_uninitialised.begin() < used)
            {
                report(where,
                       std::format("'{}' is used before '{}' is initialised",
                                   name,
                                   _tree.binding(*_uninitialised.begin()).name));
            }
        }

        [[nodiscard]] bool isInGroupOf(BindingId a, BindingId b) const
        {
            auto const* const first = std::get_if<Function>(&_tree.binding(a).definition);
            auto const* const second = std::get_if<Function>(&_tree.binding(b).definition);
            return first && second && first->group && first->group == second->group;
        }

        void setInitialised(BindingId id)
        {
            if (_uninitialised.erase(id) != 0)
                _initialised.push_back(id);
        }

        /// Makes all values but the first ones uninitialised again.
        /// @return Those values.
        std::vector<BindingId> takeBackInitialised(std::size_t count)
        {
            auto taken = std::vector<BindingId>(
                std::next(_initialised.begin(), static_cast<std::ptrdiff_t>(count)), _initialised.end());
            _uninitialised.insert(taken.begin(), taken.end());
            _initialised.resize(count);
            return taken;
        }

        // }}}

        Facts& _facts;
        Tree const& _tree;
        std::optional<BindingId> _function;

        std::unordered_map<LocalId, LocalInfo> _locals; ///< All locals bound so far.
        std::vector<LocalId> _bound;                    ///< Those in scope, in the order of binding.
        std::vector<Body> _bodies;
        std::vector<Frame> _frames;
        std::vector<std::string_view> _barriers; ///< What an exit must not leave; empty for a frame.

        std::set<BindingId> _uninitialised;       ///< In `main`: the values without a value at this place.
        std::vector<BindingId> _initialised;      ///< The others, in the order of initialisation.
        std::set<BindingId> _initialisedAnywhere; ///< The values that some `initTopLevel` was seen for.
    };
} // namespace

void checkBodies(Facts& facts)
{
    auto const bindings = facts.tree().bindings();
    for (auto const index: std::views::iota(std::size_t { 0 }, bindings.size()))
        if (auto const* function = std::get_if<Function>(&bindings[index].definition))
            BodyChecker { facts, BindingId { static_cast<uint32_t>(index) } }.checkFunction(bindings[index],
                                                                                            *function);
    BodyChecker { facts, std::nullopt }.checkMain();
}

} // namespace endo::typedtree::validation
