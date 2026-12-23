// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <iterator>
#include <optional>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Inferrer.hpp>

/// What runs later or gives several values: `lazy`, `seq`, `yield` and comprehensions.
namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;

    /// The `yield` statements of a sequence.
    struct SequenceYields
    {
        std::vector<syntax::Yield const*> adding; ///< Those that add to it.
        std::vector<syntax::Yield const*> inTry;  ///< Those that would if they were in no `try`.
        std::vector<syntax::NodeId> branches; ///< Each `if` and `match` in which one can be that adds to it.
    };

    /// Finds the `yield` statements that add to a sequence: those where nothing but blocks, branches and
    /// loops is between them and its braces.
    class YieldFinder
    {
      public:
        /// @param body The block of the sequence.
        /// @return The nodes of the statements.
        [[nodiscard]] static SequenceYields in(syntax::Expr const& body)
        {
            auto finder = YieldFinder {};
            finder._todo.push_back(&body);
            auto adding = finder.findAll();
            auto branches = std::exchange(finder._branches, {});
            // What is found from here on is in one of the `try` that were found on the way.
            while (!finder._tries.empty())
            {
                finder._todo.push_back(finder._tries.back());
                finder._tries.pop_back();
                std::ranges::copy(finder.findAll(), std::back_inserter(finder._inTry));
            }
            return { .adding = std::move(adding),
                     .inTry = std::move(finder._inTry),
                     .branches = std::move(branches) };
        }

      private:
        /// Looks at everything in `_todo`.
        [[nodiscard]] std::vector<syntax::Yield const*> findAll()
        {
            while (!_todo.empty())
            {
                auto const* const next = _todo.back();
                _todo.pop_back();
                if (std::holds_alternative<syntax::If>(next->node)
                    || std::holds_alternative<syntax::Match>(next->node))
                    _branches.push_back(next->id);
                std::visit([&](auto const& node) { look(node); }, next->node);
            }
            return std::exchange(_found, {});
        }

        void look(syntax::TryFinally const& node)
        {
            _tries.push_back(node.body.get());
            _tries.push_back(node.cleanup.get());
        }

        void look(syntax::TryWith const& node)
        {
            _tries.push_back(node.body.get());
            for (auto const& arm: node.arms)
                _tries.push_back(arm.body.get());
        }

        void look(syntax::Paren const& node) { _todo.push_back(node.inner.get()); }

        void look(syntax::LetIn const& node) { _todo.push_back(node.body.get()); }

        void look(syntax::If const& node)
        {
            for (auto const& branch: node.branches)
                _todo.push_back(branch.body.get());
            if (node.otherwise)
                _todo.push_back(node.otherwise.get());
        }

        void look(syntax::Match const& node)
        {
            for (auto const& arm: node.arms)
                _todo.push_back(arm.body.get());
        }

        void look(syntax::Block const& node)
        {
            for (auto const& statement: node.statements)
                std::visit([&](auto const& each) { look(each); }, statement->node);
        }

        void look(syntax::ExprStmt const& node) { _todo.push_back(node.expr.get()); }

        void look(syntax::While const& node) { _todo.push_back(node.body.get()); }

        void look(syntax::For const& node) { _todo.push_back(node.body.get()); }

        void look(syntax::Yield const& node) { _found.push_back(&node); }

        /// Everything else gives a value, or runs at another time.
        template <typename Node>
        void look(Node const& /*node*/)
        {
        }

        std::vector<syntax::Expr const*> _todo;
        std::vector<syntax::Expr const*> _tries; ///< The parts of a `try` that are still to be looked at.
        std::vector<syntax::Yield const*> _found;
        std::vector<syntax::NodeId> _branches;
        std::vector<syntax::Yield const*> _inTry;
    };
} // namespace

void Inferrer::visit(syntax::Expr const& expr, syntax::Lazy const& node, TermId expected)
{
    auto const value = elementOf(expected, TermKind::Lazy);
    within({ .kind = ExitKind::Nothing, .name = "a 'lazy'" }, [&] { check(*node.body, value); });
    give(expr, expected, _unifier.make(TermKind::Lazy, { value }));
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Seq const& node, TermId expected)
{
    auto const errorsBefore = _errors.count();
    auto const sequence = _sequences.size();
    _sequences.push_back(branchesOf(elementOf(expected, TermKind::Seq)));
    auto const yields = YieldFinder::in(*node.body);
    for (auto const* const yield: yields.adding)
        _yields.emplace(yield, sequence);
    if (!yields.adding.empty())
        _branchesWithYield.insert(yields.branches.begin(), yields.branches.end());
    _yieldsInTry.insert(yields.inTry.begin(), yields.inTry.end());

    within({ .kind = ExitKind::Nothing, .name = "a 'seq'" }, [&] {
        auto const type = infer(*node.body);
        if (_aliases.fit(primitive(Primitive::Unit), type))
            return;
        _errors.report(valueOf(*node.body).range,
                       "a 'seq' gives its elements with 'yield'",
                       "write 'yield' in front of it");
        _unifier.giveUp(type);
    });
    // Without some of its elements, their type can be missing for that reason only.
    if (_errors.count() > errorsBefore && _unifier.kind(_sequences[sequence].type) == TermKind::Variable)
        _unifier.giveUp(_sequences[sequence].type);
    give(expr, expected, _unifier.make(TermKind::Seq, { _sequences[sequence].type }));
}

void Inferrer::visit(syntax::Stmt const& statement, syntax::Yield const& node)
{
    auto const known = _yields.find(&node);
    if (known == _yields.end())
    {
        _errors.report(
            statement.range,
            "'yield' must be a line of its own in a 'seq', or in an 'if', 'match' or loop there, and "
            "not inside a lambda",
            _yieldsInTry.contains(&node) ? "collect the elements in a list and yield them behind the 'try'"
                                         : "");
        deeper([&] { std::ignore = infer(*node.value); });
        return;
    }
    // A 'seq' in the value adds entries, which ends the iterator.
    auto const sequence = known->second;
    if (node.kind == syntax::YieldKind::Element)
    {
        auto const type = _sequences[sequence].type;
        auto const isExpected = _sequences[sequence].isExpected;
        if (isExpected)
        {
            check(*node.value, type);
            return;
        }
        auto const [both, actual] = inferNext(*node.value, type);
        if (both)
            _sequences[sequence].type = *both;
        else
            give(*node.value, type, actual);
        return;
    }

    auto const source = inferPlain(*node.value);
    if (_unifier.kind(source) == TermKind::Variable && !_unifier.isNumber(source))
        expect(source, _unifier.make(TermKind::Seq, { fresh() }));
    auto const kind = _unifier.kind(source);
    if (kind != TermKind::Seq && kind != TermKind::List)
    {
        if (kind == TermKind::Any)
            return;
        auto write = TermWriter { _unifier };
        _errors.report(valueOf(*node.value).range,
                       std::format("'yield!' needs a sequence or a list, got {}", write(source)),
                       "write 'yield'");
        _unifier.giveUp(source);
        return;
    }
    auto& type = _sequences[sequence].type;
    auto const isExpected = _sequences[sequence].isExpected;
    auto const both = isExpected ? std::nullopt : _aliases.join(type, _unifier.part(source, 0));
    if (both)
        type = *both;
    else
        give(*node.value, _unifier.make(kind, { type }), source);
}

TermId Inferrer::checkSource(syntax::Expr const& source)
{
    auto const type = inferPlain(source);
    auto const element = fresh();
    auto const kind = _unifier.kind(type) == TermKind::Seq ? TermKind::Seq : TermKind::List;
    give(source, _unifier.make(kind, { element }), type);
    return element;
}

void Inferrer::visit(syntax::Expr const& expr, syntax::Comprehension const& node, TermId expected)
{
    for (auto const& generator: node.generators)
    {
        bind(*generator.pattern, checkSource(*generator.source));
        if (generator.guard)
            check(*generator.guard, primitive(Primitive::Bool));
    }
    auto const element = elementOf(expected, TermKind::List);
    check(*node.body, element);
    give(expr, expected, _unifier.make(TermKind::List, { element }));
}

} // namespace endo::frontend
