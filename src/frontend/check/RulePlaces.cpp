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

#include <frontend/check/CommandPlaces.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/check/Rules.hpp>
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

    /// Where `exit` cannot stand, not even in a script, and neither can commands for top-level code.
    constexpr auto NoExit = std::to_array<Surrounding>(
        { Surrounding::Function, Surrounding::Lazy, Surrounding::Seq, Surrounding::Condition });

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

        void found(syntax::Expr const& expr, syntax::CommandExpr const& node)
        {
            checkScope(node);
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

        void found(syntax::Expr const& expr, syntax::Name const& /*name*/) { checkExit(expr); }

        void found(syntax::Expr const& expr, syntax::BuiltinName const& /*name*/) { checkExit(expr); }

        /// Reports a name of `exit` that cannot stand where it does.
        void checkExit(syntax::Expr const& expr)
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
        /// @return Whether the code around the place can run at another time than the line or file.
        [[nodiscard]] bool isInFunction() const
        {
            return std::ranges::any_of(
                around(), [](Surrounding each) { return std::ranges::contains(std::span { NoExit }, each); });
        }

        /// @return What is around the place that a command for top-level code cannot stand in; empty if
        ///         nothing is.
        [[nodiscard]] std::string_view borderOfTopLevel() const
        {
            if (isInFunction())
                return "a function";
            return std::ranges::contains(around(), Surrounding::Module) ? "a module" : std::string_view {};
        }

        /// Reports a command of the prompt that is only for top-level code.
        void checkScope(syntax::CommandExpr const& node)
        {
            auto const border = borderOfTopLevel();
            auto const isTyped = _input.part != nullptr;
            if (border.empty() || (!isTyped && _input.file.resolved.sources == SourceAccess::Refused))
                return;
            // All others have been reported in a file.
            auto const isMeant = [&](CommandScope scope) {
                return isTyped ? scope != CommandScope::Everywhere : scope == CommandScope::TopLevel;
            };
            for (auto const& stage: node.stages)
            {
                auto const* const program = std::get_if<syntax::ProgramStage>(&stage);
                auto const* const builtin = program == nullptr ? nullptr : builtinCommandOf(*program);
                if (builtin != nullptr && isMeant(builtin->scope))
                    _reports.error(program->program.range,
                                   std::format("'{}' cannot run in {}", builtin->name, border),
                                   builtin->scope == CommandScope::TopLevel
                                       ? "write 'import' to use the definitions of another file"
                                       : "write it on a line of its own");
            }
        }

        /// Reports an `exit` if its place is wrong.
        /// @return Whether it is.
        [[nodiscard]] bool refuseExit(syntax::Expr const& expr)
        {
            if (!isInFunction()
                && (_input.part != nullptr || _input.file.resolved.kind == typedtree::FileKind::Script))
                return false;
            if (_input.part == nullptr && _input.file.resolved.kind == typedtree::FileKind::Session)
                _reports.error(
                    expr.range, std::string { NoExitInSessionFile }, std::string { InsteadOfExit });
            else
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
