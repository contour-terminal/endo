// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <ranges>
#include <span>
#include <utility>

#include <codegen/DebugScopes.hpp>
#include <codegen/DebugTables.hpp>

namespace endo::codegen
{

namespace
{
    using namespace typedtree;

    [[nodiscard]] SourcePlace startOf(SourceRange const& range) noexcept
    {
        return { .line = range.line, .column = range.column };
    }

    [[nodiscard]] SourcePlace endOf(SourceRange const& range) noexcept
    {
        return { .line = range.endLine, .column = range.endColumn };
    }

    [[nodiscard]] SourceRange between(SourcePlace start, SourcePlace end) noexcept
    {
        return { .line = start.line, .column = start.column, .endLine = end.line, .endColumn = end.column };
    }

    /// Goes through a function and notes what binds a local.
    class ScopeFinder
    {
      public:
        explicit ScopeFinder(Tree const& tree): _tree { &tree } {}

        /// @param params The parameters of a function.
        /// @param body Its body, where they can be used.
        void addParameters(std::span<Param const> params, Expr const& body)
        {
            // The clauses of the function, such as a `requires`, are run in its body and stand in front of
            // it.
            auto start = startOf(body.range);
            if (std::holds_alternative<BlockExpr>(body.kind))
                for (auto const child: body.children)
                    if (auto const place = startOf(_tree->expr(child).range); place.line > 0)
                        start = std::min(start, place);
            for (auto const& param: params)
                add(param.local,
                    param.name,
                    param.type,
                    VariableKind::Parameter,
                    between(start, endOf(body.range)));
        }

        /// @param root An expression, whose own `let` can be used until its end.
        void visit(ExprId root)
        {
            // Not recursive, since a list of the source can be nested deeply.
            _pending.push_back({ .id = root, .scopeEnd = endOf(_tree->expr(root).range) });
            while (!_pending.empty())
            {
                auto const [id, scopeEnd] = _pending.back();
                _pending.pop_back();
                visitNode(_tree->expr(id), scopeEnd);
            }
        }

        [[nodiscard]] std::map<LocalId, SourceLocal> take() && { return std::move(_locals); }

      private:
        /// An expression that was not looked at yet.
        struct Pending
        {
            ExprId id {};         ///< The expression.
            SourcePlace scopeEnd; ///< Where the innermost block around it ends.
        };

        void add(LocalId local,
                 std::string const& name,
                 TypeId type,
                 VariableKind kind,
                 SourceRange const& visible)
        {
            // Each side of an or-pattern binds the same local.
            _locals.try_emplace(local,
                                SourceLocal { .name = name, .type = type, .kind = kind, .visible = visible });
        }

        void visitNode(Expr const& expr, SourcePlace scopeEnd)
        {
            auto const typeOf = [&](ExprId id) {
                return _tree->expr(id).type;
            };
            auto const rangeOf = [&](ExprId id) {
                return _tree->expr(id).range;
            };
            auto const behind = between(endOf(expr.range), scopeEnd);
            auto const isBlock = std::holds_alternative<BlockExpr>(expr.kind);
            // A lambda ends the scope as well: its body need not be a block.
            auto const isScope = isBlock || std::holds_alternative<LambdaExpr>(expr.kind);
            std::visit(
                core::Overloaded {
                    [&](LetExpr const& let) {
                        add(let.local, let.name, typeOf(expr.children[0]), VariableKind::Local, behind);
                    },
                    [&](LetRecExpr const& group) {
                        for (auto const& [name, child]: std::views::zip(group.names, expr.children))
                            add(name.local,
                                name.name,
                                typeOf(child),
                                VariableKind::Local,
                                // They can use each other.
                                between(startOf(expr.range), scopeEnd));
                    },
                    [&](LambdaExpr const& lambda) {
                        addParameters(lambda.params, _tree->expr(expr.children[0]));
                    },
                    [&](ForListExpr const& loop) { addElement(loop, expr); },
                    [&](ForSeqExpr const& loop) { addElement(loop, expr); },
                    [&](ForRangeExpr const& loop) {
                        add(loop.local,
                            loop.name,
                            typeOf(expr.children[0]),
                            VariableKind::Local,
                            rangeOf(expr.children[3]));
                    },
                    [](auto const&) {},
                },
                expr.kind);
            for (auto const child: expr.children)
                _pending.push_back({ .id = child, .scopeEnd = isScope ? endOf(expr.range) : scopeEnd });
            for (auto const& arm: armsOf(expr))
            {
                auto const body = rangeOf(arm.body);
                addPattern(arm.pattern,
                           between(startOf(arm.guard ? rangeOf(*arm.guard) : body), endOf(body)));
                if (arm.guard)
                    _pending.push_back({ .id = *arm.guard, .scopeEnd = scopeEnd });
                _pending.push_back({ .id = arm.body, .scopeEnd = endOf(body) });
            }
        }

        /// Adds the variable of a loop over a list or sequence.
        template <typename Loop>
        void addElement(Loop const& loop, Expr const& expr)
        {
            auto const parts = partsOf(_tree->types()[_tree->expr(expr.children[0]).type]);
            add(loop.local,
                loop.name,
                parts.front(),
                VariableKind::Local,
                _tree->expr(expr.children[1]).range);
        }

        void addPattern(PatternId id, SourceRange const& visible)
        {
            auto const& pattern = _tree->pattern(id);
            if (auto const* const bind = std::get_if<BindPattern>(&pattern.kind))
                add(bind->local, bind->name, pattern.type, VariableKind::Local, visible);
            else if (auto const* const as = std::get_if<AsPattern>(&pattern.kind))
                add(as->local, as->name, pattern.type, VariableKind::Local, visible);
            for (auto const child: pattern.children)
                addPattern(child, visible);
        }

        Tree const* _tree; ///< Never null.
        std::vector<Pending> _pending;
        std::map<LocalId, SourceLocal> _locals;
    };
} // namespace

std::map<LocalId, SourceLocal> localsOf(Tree const& tree, std::optional<BindingId> function)
{
    auto finder = ScopeFinder { tree };
    if (function)
    {
        auto const& definition = std::get<Function>(tree.binding(*function).definition);
        finder.addParameters(definition.params, tree.expr(definition.body));
        finder.visit(definition.body);
    }
    else
    {
        for (auto const statement: tree.main().statements)
            finder.visit(statement);
    }
    return std::move(finder).take();
}

std::vector<DebugVariable const*> visibleAt(DebugTables const& tables, uint32_t function, SourcePlace place)
{
    auto found = std::vector<DebugVariable const*> {};
    for (auto const& variable:
         std::ranges::equal_range(tables.variables, function, {}, &DebugVariable::function))
    {
        if (place < startOf(variable.visible) || place >= endOf(variable.visible))
            continue;
        auto const same = std::ranges::find(found, variable.name, &DebugVariable::name);
        if (same == found.end())
        {
            found.push_back(&variable);
            continue;
        }
        // The scopes that contain a place lie in each other, so the one that starts last is the innermost.
        if (startOf(variable.visible) < startOf((*same)->visible))
            continue;
        found.erase(same);
        found.push_back(&variable);
    }
    return found;
}

} // namespace endo::codegen
