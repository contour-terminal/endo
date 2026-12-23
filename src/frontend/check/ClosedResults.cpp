// SPDX-License-Identifier: Apache-2.0
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/check/ClosedResults.hpp>
#include <frontend/check/ValueParts.hpp>

namespace endo::frontend
{

namespace
{
    /// The work behind closedResultsOf().
    class Finder
    {
      public:
        Finder(TypedFile const& file, ClosedNames const& closed): _file { file }, _closed { closed } {}

        [[nodiscard]] std::vector<ClosedResult> find(syntax::Expr const& expr) &&
        {
            checkValue(expr);
            checkExits(expr);
            return std::move(_found);
        }

      private:
        /// Finds each closed value that an expression gives, alone or as a part of something new. What a
        /// function computes from it is no such value.
        void checkValue(syntax::Expr const& value)
        {
            auto left = std::vector { &value };
            while (!left.empty())
            {
                auto const& next = *left.back();
                left.pop_back();
                if (auto const* const local = localOf(next.id))
                    if (auto const name = _closed.find(local->local); name != _closed.end())
                        _found.push_back({ .range = next.range, .name = name->second });
                // Which part is read from a value is not looked at.
                if (std::holds_alternative<syntax::Field>(next.node)
                    || std::holds_alternative<syntax::Index>(next.node))
                    continue;
                if (auto const* const list = std::get_if<syntax::Comprehension>(&next.node))
                    left.push_back(list->body.get());
                else
                    left.append_range(valuesIn(_file, next, CallResult::New));
            }
        }

        /// Finds each closed value that a `?` passes on to what is around the block.
        template <typename Part>
        void checkExits(Part const& part)
        {
            std::visit(
                [&](auto const& node) {
                    using Node = std::remove_cvref_t<decltype(node)>;
                    auto const visit = [&](auto const& child) {
                        checkExits(child);
                    };
                    if constexpr (std::is_same_v<Node, syntax::Lambda>
                                  || std::is_same_v<Node, syntax::PlaceholderLambda>
                                  || std::is_same_v<Node, syntax::Lazy> || std::is_same_v<Node, syntax::Seq>)
                    {
                        return; // A `?` in it leaves only that.
                    }
                    else if constexpr (std::is_same_v<Node, syntax::TryWith>)
                    {
                        for (auto const& arm: node.arms) // They take what the body passes on.
                            syntax::forEachChild(arm, visit);
                    }
                    else if constexpr (std::is_same_v<Node, syntax::Let>)
                    {
                        for (auto const& binding: node.bindings)
                            if (binding.parameters.empty())
                                syntax::forEachChild(binding, visit);
                    }
                    else
                    {
                        syntax::forEachChild(node, visit);
                    }
                    if constexpr (std::is_same_v<Node, syntax::Unary>)
                        if (node.op == syntax::UnaryOp::Propagate)
                            checkErrors(*node.operand);
                },
                part.node);
        }

        /// Finds each closed value in an `Error` that an expression gives.
        void checkErrors(syntax::Expr const& result)
        {
            auto left = std::vector { &result };
            while (!left.empty())
            {
                auto const& next = *left.back();
                left.pop_back();
                auto const* const made = madeCase(next);
                if (made == nullptr)
                    left.append_range(valuesIn(_file, next, CallResult::New));
                else if (made->name == "Error")
                    for (auto const* const argument: argumentsOf(_file, next))
                        checkValue(*argument);
            }
        }

        /// @return The case that a call makes a value of, or null.
        [[nodiscard]] CaseRef const* madeCase(syntax::Expr const& expr) const
        {
            if (auto const* const call = std::get_if<syntax::Call>(&expr.node))
                return caseOf(_file, *call->callee);
            auto const* const pipe = std::get_if<syntax::Binary>(&expr.node);
            return pipe == nullptr || pipe->op != syntax::BinaryOp::Pipe ? nullptr
                                                                         : caseOf(_file, *pipe->right);
        }

        [[nodiscard]] LocalRef const* localOf(syntax::NodeId node) const
        {
            auto const target = _file.resolved.targets.find(node);
            return target == _file.resolved.targets.end() ? nullptr : std::get_if<LocalRef>(&target->second);
        }

        TypedFile const& _file;
        ClosedNames const& _closed;
        std::vector<ClosedResult> _found;
    };
} // namespace

std::vector<ClosedResult> closedResultsOf(TypedFile const& file,
                                          syntax::Expr const& expr,
                                          ClosedNames const& closed)
{
    return closed.empty() ? std::vector<ClosedResult> {} : Finder { file, closed }.find(expr);
}

} // namespace endo::frontend
