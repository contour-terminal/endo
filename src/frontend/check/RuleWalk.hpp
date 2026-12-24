// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// What a part of a program is inside of, as far as a rule depends on it.
enum class Surrounding : uint8_t
{
    Function, ///< A function with parameters, a lambda, or the `get` or `set` of a property.
    /// Everything in a comprehension but its first source. It is no function: it turns into a loop, but not
    /// into one that `break` can leave.
    Comprehension,
    Lazy,      ///< The body of a `lazy`.
    Seq,       ///< The body of a `seq`.
    Loop,      ///< The body of a loop.
    Finally,   ///< What stands behind `finally`.
    Module,    ///< The definitions of a `module M =`.
    Condition, ///< A clause, `where`, `assert` or `assume`.
};

/// Goes through a file from the outside to the inside, and knows what is around each part.
///
/// A rule derives from it and has a function `found(whole, node)` for each kind of node that it is about.
/// `whole` is the Expr, Stmt, Pattern or TypeExpr with the node. It is called before the parts of the node
/// are visited.
class RuleWalk
{
  public:
    /// Visits a part of a program and all that is inside.
    template <typename Self, typename Whole>
    void visit(this Self& self, Whole const& whole)
    {
        std::visit(
            [&](auto const& node) {
                if constexpr (requires { self.found(whole, node); })
                    self.found(whole, node);
                self.visitParts(node);
            },
            whole.node);
    }

    /// Visits all statements of a file.
    template <typename Self>
    void visitAll(this Self& self, syntax::File const& file)
    {
        for (auto const& statement: file.statements)
            self.visit(*statement);
    }

  protected:
    /// @return What is around the current part, the outermost first.
    [[nodiscard]] std::vector<Surrounding> const& around() const noexcept { return _around; }

  private:
    template <typename Self, typename Part>
    void visitInside(this Self& self, Surrounding surrounding, Part const& part)
    {
        self._around.push_back(surrounding);
        if constexpr (requires { part.node; })
            self.visit(part);
        else
            syntax::forEachChild(part, [&](auto const& child) { self.visit(child); });
        self._around.pop_back();
    }

    template <typename Self>
    void visitCondition(this Self& self, syntax::ExprPtr const& condition)
    {
        if (condition)
            self.visitInside(Surrounding::Condition, *condition);
    }

    // {{{ The parts of each kind of node

    template <typename Self>
    void visitParts(this Self& self, syntax::Lambda const& node)
    {
        self.visitInside(Surrounding::Function, node);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::PlaceholderLambda const& node)
    {
        self.visitInside(Surrounding::Function, node);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::Comprehension const& node)
    {
        auto const generators = std::span { node.generators };
        self.visit(*generators.front().source);
        self._around.push_back(Surrounding::Comprehension);
        for (auto const& generator: generators)
        {
            if (&generator != &generators.front())
                self.visit(*generator.source);
            self.visit(*generator.pattern);
            self.visitChildren(generator.guard);
        }
        self.visit(*node.body);
        self._around.pop_back();
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::Lazy const& node)
    {
        self.visitInside(Surrounding::Lazy, node);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::Seq const& node)
    {
        self.visitInside(Surrounding::Seq, node);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::ModuleDecl const& node)
    {
        self.visitInside(Surrounding::Module, node);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::TryFinally const& node)
    {
        self.visit(*node.body);
        self.visitInside(Surrounding::Finally, *node.cleanup);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::While const& node)
    {
        self.visit(*node.condition);
        self.visitClauses(node.clauses);
        self.visitInside(Surrounding::Loop, *node.body);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::For const& node)
    {
        self.visit(*node.pattern);
        self.visit(*node.source);
        self.visitClauses(node.clauses);
        self.visitInside(Surrounding::Loop, *node.body);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::Let const& node)
    {
        for (auto const& binding: node.bindings)
            self.visitBinding(
                binding, binding.parameters.empty() ? std::nullopt : std::optional { Surrounding::Function });
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::PropertyDecl const& node)
    {
        for (auto const& accessor: node.accessors)
            self.visitBinding(accessor.function, Surrounding::Function);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::Assert const& node)
    {
        self.visitCondition(node.condition);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::Assume const& node)
    {
        self.visitCondition(node.condition);
        self.visitChildren(node.reason);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::TypeDecl const& node)
    {
        self.visitChildren(node.parameters);
        self.visitChildren(node.definition);
        self.visitCondition(node.condition);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::ConditionedType const& node)
    {
        self.visit(*node.base);
        self.visitCondition(node.condition);
    }

    template <typename Self>
    void visitParts(this Self& self, syntax::ValueArgument const& node)
    {
        self.visitCondition(node.value);
    }

    /// Everything else has no part that differs from the others.
    template <typename Self, typename Node>
    void visitParts(this Self& self, Node const& node)
    {
        syntax::forEachChild(node, [&](auto const& child) { self.visit(child); });
    }

    // }}}

    /// Visits what a member of a node holds.
    template <typename Self, typename Member>
    void visitChildren(this Self& self, Member const& member)
    {
        auto const visit = [&](auto const& child) {
            self.visit(child);
        };
        syntax::detail::MemberVisitor<decltype(visit)> { visit }(member);
    }

    template <typename Self>
    void visitClauses(this Self& self, syntax::Clauses const& clauses)
    {
        for (auto const& clause: clauses.conditions)
            self.visitCondition(clause.condition);
    }

    /// @param surrounding What the parts of the definition are inside of, if anything.
    template <typename Self>
    void visitBinding(this Self& self, syntax::Binding const& binding, std::optional<Surrounding> surrounding)
    {
        // The name of a function belongs to what is around it.
        self.visit(*binding.target);
        if (surrounding)
            self._around.push_back(*surrounding);
        self.visitChildren(binding.parameters);
        self.visitChildren(binding.type);
        self.visitClauses(binding.clauses);
        self.visitChildren(binding.body);
        if (surrounding)
            self._around.pop_back();
    }

    std::vector<Surrounding> _around;
};

} // namespace endo::frontend
