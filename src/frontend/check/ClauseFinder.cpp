// SPDX-License-Identifier: Apache-2.0
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/check/ClauseFinder.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::ClauseKind;

    /// What happens with a function inside of what is looked at.
    enum class InnerFunctions : uint8_t
    {
        Skipped,  ///< It has a list of its own, and what is found is what the tree has no checks for.
        Included, ///< The tree does not have it, so nothing else lists its clauses, and it has no checks at
                  ///< all.
    };

    /// Walks over a part of the syntax tree. Only what is nested in the source leads to nested calls.
    class ClauseFinder
    {
      public:
        explicit ClauseFinder(InnerFunctions inner): _inner { inner } {}

        [[nodiscard]] ClauseKinds found() && { return std::move(_found); }

        /// Looks at a part of the tree that is no node, or below a node.
        template <typename Part>
        void below(Part const& part)
        {
            syntax::forEachChild(part, [&](auto const& child) { visit(child); });
        }

        void visit(syntax::Pattern const& pattern) { below(pattern); }

        void visit(syntax::TypeExpr const& type)
        {
            if (auto const* const conditioned = std::get_if<syntax::ConditionedType>(&type.node))
            {
                _found.insert(ClauseKind::Where);
                visit(*conditioned->base);
                condition(*conditioned->condition);
                return;
            }
            below(type);
        }

        void visit(syntax::Expr const& expr)
        {
            auto const isFunction = std::holds_alternative<syntax::Lambda>(expr.node)
                                    || std::holds_alternative<syntax::PlaceholderLambda>(expr.node);
            if (isFunction && _inner == InnerFunctions::Skipped)
                return;
            if (auto const* const lambda = std::get_if<syntax::Lambda>(&expr.node))
                for (auto const& clause: lambda->clauses.conditions)
                    leftOut(clause.kind);
            below(expr);
        }

        void visit(syntax::Stmt const& statement)
        {
            std::visit([&](auto const& node) { visitStatement(node); }, statement.node);
        }

        /// Looks at what stands between the name of a definition and its right side, without the parameters.
        void head(syntax::Binding const& definition)
        {
            if (definition.type)
                visit(*definition.type);
            for (auto const& clause: definition.clauses.conditions)
                if (isLeftOut(definition, clause.kind))
                    leftOut(clause.kind);
            clauses(definition.clauses);
        }

        /// Looks at a definition and all functions in it, if they are included.
        void whole(syntax::Binding const& definition)
        {
            head(definition);
            visit(*definition.target);
            below(definition.parameters);
            visit(*definition.body);
        }

        void below(std::span<syntax::Parameter const> parameters)
        {
            for (auto const& parameter: parameters)
                below(parameter);
        }

        void clauses(syntax::Clauses const& clauses)
        {
            for (auto const& clause: clauses.conditions)
                if (clause.kind == syntax::ClauseKind::Decreases)
                    condition(*clause.condition);
                else
                    visit(*clause.condition);
        }

      private:
        /// @return Whether a clause of a definition is not checked. What `result` is in the `ensures` in
        /// front of a
        ///         whole `fun` is that function.
        [[nodiscard]] bool isLeftOut(syntax::Binding const& definition, syntax::ClauseKind kind) const
        {
            if (_inner == InnerFunctions::Included)
                return true;
            // A value can only promise something, and a whole `fun` can only ask for something.
            auto const isValue = wholeLambda(definition) == nullptr;
            return definition.parameters.empty() && (kind == syntax::ClauseKind::Ensures) != isValue;
        }

        void leftOut(syntax::ClauseKind kind)
        {
            if (kind == syntax::ClauseKind::Requires)
                _found.insert(ClauseKind::Requires);
            else if (kind == syntax::ClauseKind::Ensures)
                _found.insert(ClauseKind::Ensures);
            else if (kind == syntax::ClauseKind::Invariant)
                _found.insert(ClauseKind::Invariant);
        }

        /// The tree does not have the condition, so nothing in it has a list of its own.
        void condition(syntax::Expr const& expr)
        {
            auto const outside = std::exchange(_inner, InnerFunctions::Included);
            visit(expr);
            _inner = outside;
        }

        void loopClauses(syntax::Clauses const& all)
        {
            if (_inner == InnerFunctions::Included)
                for (auto const& clause: all.conditions)
                    leftOut(clause.kind);
            clauses(all);
        }

        template <typename Node>
        void visitStatement(Node const& node)
        {
            below(node);
        }

        void visitStatement(syntax::Let const& let)
        {
            for (auto const& binding: let.bindings)
            {
                auto const isFunction = !binding.parameters.empty() || wholeLambda(binding) != nullptr;
                if (!isFunction || _inner == InnerFunctions::Included)
                    whole(binding);
            }
        }

        void visitStatement(syntax::PropertyDecl const& property)
        {
            if (_inner == InnerFunctions::Included)
                for (auto const& accessor: property.accessors)
                    whole(accessor.function);
        }

        void visitStatement(syntax::TypeDecl const& /*type*/) {}

        void visitStatement(syntax::While const& loop)
        {
            loopClauses(loop.clauses);
            visit(*loop.condition);
            visit(*loop.body);
        }

        void visitStatement(syntax::For const& loop)
        {
            loopClauses(loop.clauses);
            visit(*loop.pattern);
            visit(*loop.source);
            visit(*loop.body);
        }

        void visitStatement(syntax::Assert const& node)
        {
            if (_inner == InnerFunctions::Included)
                _found.insert(ClauseKind::Assert);
            visit(*node.condition);
        }

        void visitStatement(syntax::Assume const& node)
        {
            if (_inner == InnerFunctions::Included)
                _found.insert(ClauseKind::Assume);
            visit(*node.condition);
        }

        ClauseKinds _found;
        InnerFunctions _inner;
    };
} // namespace

syntax::Expr const* wholeLambda(syntax::Binding const& definition)
{
    auto const* body = definition.body.get();
    while (auto const* const paren = std::get_if<syntax::Paren>(&body->node))
        body = paren->inner.get();
    return definition.parameters.empty() && std::holds_alternative<syntax::Lambda>(body->node) ? body
                                                                                               : nullptr;
}

syntax::Expr const* wholePlaceholderLambda(syntax::Binding const& definition)
{
    auto const* body = definition.body.get();
    while (auto const* const paren = std::get_if<syntax::Paren>(&body->node))
        body = paren->inner.get();
    auto const isWhole = definition.parameters.empty() && !definition.clauses.uses
                         && definition.clauses.conditions.empty()
                         && std::holds_alternative<syntax::PlaceholderLambda>(body->node);
    return isWhole ? body : nullptr;
}

FunctionParts partsOf(syntax::Lambda const& function, syntax::Binding const* definition)
{
    return { .parameters = function.parameters,
             .result = function.type.get(),
             .clauses = &function.clauses,
             .definition = definition,
             .body = function.body.get() };
}

FunctionParts partsOf(syntax::Binding const& definition)
{
    return { .parameters = definition.parameters,
             .result = definition.type.get(),
             .clauses = nullptr,
             .definition = &definition,
             .body = definition.body.get() };
}

ClauseKinds clausesOf(FunctionParts const& function)
{
    auto finder = ClauseFinder { InnerFunctions::Skipped };
    finder.below(function.parameters);
    if (function.result != nullptr)
        finder.visit(*function.result);
    if (function.definition != nullptr)
        finder.head(*function.definition);
    if (function.clauses != nullptr)
        finder.clauses(*function.clauses);
    if (function.body != nullptr)
        finder.visit(*function.body);
    return std::move(finder).found();
}

ClauseKinds clausesOfMain(std::span<syntax::StmtPtr const> statements)
{
    auto finder = ClauseFinder { InnerFunctions::Skipped };
    for (auto const& statement: statements)
        finder.visit(*statement);
    return std::move(finder).found();
}

ClauseKinds allClausesIn(syntax::Binding const& definition)
{
    auto finder = ClauseFinder { InnerFunctions::Included };
    finder.whole(definition);
    return std::move(finder).found();
}

} // namespace endo::frontend
