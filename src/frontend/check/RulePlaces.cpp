// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <variant>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend
{

namespace
{
    /// Something that `break` and `continue` cannot leave.
    struct Border
    {
        Surrounding surrounding {}; ///< What it is.
        std::string_view name;      ///< What a message calls it.
        std::string_view hint;      ///< What to write instead.
    };

    constexpr auto Borders = std::to_array<Border>({
        { .surrounding = Surrounding::Function,
          .name = "a function",
          .hint = "use 'for' in place of the function, or write the loop inside of it" },
        { .surrounding = Surrounding::Comprehension,
          .name = "a comprehension",
          .hint = "use a 'for' loop in place of it" },
        { .surrounding = Surrounding::Lazy,
          .name = "a 'lazy'",
          .hint = "write the loop inside of the 'lazy'" },
        { .surrounding = Surrounding::Seq, .name = "a 'seq'", .hint = "write the loop inside of the 'seq'" },
        { .surrounding = Surrounding::Finally,
          .name = "a 'finally'",
          .hint = "write it on a line of its own behind the 'try'" },
        { .surrounding = Surrounding::Condition,
          .name = "a condition",
          .hint = "write the loop inside of a function, and call that" },
    });

    /// Where `exit` cannot stand, not even in a script.
    constexpr auto NoExit = std::to_array<Surrounding>({ Surrounding::Function,
                                                         Surrounding::Comprehension,
                                                         Surrounding::Lazy,
                                                         Surrounding::Seq,
                                                         Surrounding::Condition });

    /// Finds what stands where it may not.
    class Places: public RuleWalk
    {
      public:
        Places(RuleInput const& input, Reports& reports): _input { input }, _reports { reports } {}

        // {{{ break and continue

        void found(syntax::Stmt const& statement, syntax::Break const& /*node*/)
        {
            checkLoop(statement, "break");
        }

        void found(syntax::Stmt const& statement, syntax::Continue const& /*node*/)
        {
            checkLoop(statement, "continue");
        }

        // }}}
        // {{{ Commands

        void found(syntax::Expr const& expr, syntax::CommandExpr const& /*node*/)
        {
            if (std::ranges::contains(around(), Surrounding::Condition))
                _reports.error(expr.range, "a command cannot run in a condition", "run it in a function");
        }

        // }}}
        // {{{ exit

        void found(syntax::Expr const& /*expr*/, syntax::Call const& call)
        {
            _called.insert(call.callee->id);
        }

        void found(syntax::Expr const& /*expr*/, syntax::Binary const& node)
        {
            if (node.op == syntax::BinaryOp::Pipe)
                _called.insert(node.right->id);
        }

        void found(syntax::Expr const& expr, syntax::Name const& /*name*/)
        {
            auto const target = _input.file.resolved.targets.find(expr.id);
            if (target == _input.file.resolved.targets.end() || !isExit(target->second) || refuseExit(expr))
                return;
            if (!_called.contains(expr.id))
                _reports.error(
                    expr.range, "'exit' cannot be used as a value", "write it with its code: 'exit 1'");
        }

        /// `code.exit` is a call.
        void found(syntax::Expr const& expr, syntax::Field const& /*field*/)
        {
            auto const member = _input.file.members.find(expr.id);
            if (member != _input.file.members.end() && isExit(member->second.function))
                std::ignore = refuseExit(expr);
        }

        // }}}

      private:
        [[nodiscard]] static bool isExit(Target const& target)
        {
            auto const* const builtin = std::get_if<BuiltinRef>(&target);
            return builtin != nullptr && builtin->name == "exit";
        }

        /// Reports an `exit` if its place is wrong.
        /// @return Whether it is.
        [[nodiscard]] bool refuseExit(syntax::Expr const& expr)
        {
            auto const isInside = std::ranges::any_of(
                around(), [](Surrounding each) { return std::ranges::contains(std::span { NoExit }, each); });
            if (!isInside && _input.file.resolved.kind == typedtree::FileKind::Script)
                return false;
            _reports.error(expr.range,
                           "'exit' is only allowed at the top level of a script",
                           "return a result, and call 'exit' where it is used");
            return true;
        }

        void checkLoop(syntax::Stmt const& statement, std::string_view word)
        {
            if (!around().empty() && around().back() == Surrounding::Loop)
                return;
            if (!std::ranges::contains(around(), Surrounding::Loop))
            {
                _reports.error(
                    statement.range, std::format("'{}' stands outside of a loop", word), "remove it");
                return;
            }
            // There is a loop, but something stands in between.
            if (auto const* const border = syntax::findRow(Borders, around().back(), &Border::surrounding))
                _reports.error(statement.range,
                               std::format("'{}' cannot leave {}", word, border->name),
                               std::string { border->hint });
        }

        RuleInput const& _input;
        Reports& _reports;
        /// What is called. A call is visited before its parts.
        std::unordered_set<syntax::NodeId> _called;
    };
} // namespace

void checkPlaces(RuleInput const& input, Reports& reports)
{
    auto rule = Places { input, reports };
    rule.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
