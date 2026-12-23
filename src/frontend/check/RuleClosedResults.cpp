// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <variant>
#include <vector>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/check/ValueParts.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// Finds values of a `let use` that leave its block, which has closed them then.
    class ClosedResults: public RuleWalk
    {
      public:
        ClosedResults(RuleInput const& input, Reports& reports): _file { input.file }, _reports { reports } {}

        void found(syntax::Expr const& expr, syntax::Block const& node)
        {
            auto closed = Closed {};
            for (auto const& statement: node.statements)
                add(*statement, closed);
            check(expr, closed);
        }

        void found(syntax::Expr const& expr, syntax::LetIn const& node)
        {
            auto closed = Closed {};
            add(*node.definition, closed);
            check(expr, closed);
        }

      private:
        /// The names of the values that a block closes.
        using Closed = std::unordered_map<typedtree::LocalId, std::string>;

        void add(syntax::Stmt const& statement, Closed& closed) const
        {
            auto const* const let = std::get_if<syntax::Let>(&statement.node);
            if (let == nullptr || let->kind != syntax::LetKind::Use)
                return;
            for (auto const& binding: let->bindings)
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& name) {
                    if (auto const* const local = localOf(name.id))
                        closed.emplace(local->local, std::get<syntax::NamePattern>(name.node).name);
                });
        }

        /// @param block What closes the values at its end.
        void check(syntax::Expr const& block, Closed const& closed)
        {
            if (closed.empty())
                return;
            checkValue(block, closed);
            checkExits(block, closed);
        }

        /// Reports each closed value that an expression gives, alone or as a part of something new. What a
        /// function computes from it is no such value.
        void checkValue(syntax::Expr const& value, Closed const& closed)
        {
            auto left = std::vector { &value };
            while (!left.empty())
            {
                auto const& next = *left.back();
                left.pop_back();
                if (auto const* const local = localOf(next.id))
                    if (auto const name = closed.find(local->local); name != closed.end())
                        _reports.error(next.range,
                                       std::format("'{}' is closed at the end of this block", name->second),
                                       "write 'let manual', and close it in the caller");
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

        /// Reports each closed value that a `?` passes on to what is around the block.
        template <typename Part>
        void checkExits(Part const& part, Closed const& closed)
        {
            std::visit(
                [&](auto const& node) {
                    using Node = std::remove_cvref_t<decltype(node)>;
                    auto const visit = [&](auto const& child) {
                        checkExits(child, closed);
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
                            checkErrors(*node.operand, closed);
                },
                part.node);
        }

        /// Reports each closed value in an `Error` that an expression gives.
        void checkErrors(syntax::Expr const& result, Closed const& closed)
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
                        checkValue(*argument, closed);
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
        Reports& _reports;
    };
} // namespace

void checkClosedResults(RuleInput const& input, Reports& reports)
{
    auto rule = ClosedResults { input, reports };
    rule.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
