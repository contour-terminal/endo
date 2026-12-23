// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <string_view>
#include <utility>
#include <variant>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// A part of a `seq` that closes a value when it ends.
    struct Closer
    {
        std::string_view name;   ///< What a message calls it.
        bool isReported = false; ///< Whether a `yield` in it was reported. All others are the same mistake.
    };

    constexpr auto ClosingBlock = std::string_view { "a block with 'let use'" };

    /// Finds every `yield` that a `seq` can stop at while a value is open.
    class Yields: public RuleWalk
    {
      public:
        Yields(RuleInput const& input, Reports& reports): _input { input }, _reports { reports } {}

        void found(syntax::Expr const& /*expr*/, syntax::Seq const& node) { look(*node.body, nullptr); }

      private:
        // {{{ The parts where a `yield` can stand. `closer` is what closes a value around them, or null.

        void look(syntax::Expr const& expr, Closer* closer)
        {
            std::visit([&](auto const& node) { lookInside(node, closer); }, expr.node);
        }

        void lookInside(syntax::Paren const& node, Closer* closer) { look(*node.inner, closer); }

        void lookInside(syntax::If const& node, Closer* closer)
        {
            for (auto const& branch: node.branches)
                look(*branch.body, closer);
            if (node.otherwise)
                look(*node.otherwise, closer);
        }

        void lookInside(syntax::Match const& node, Closer* closer)
        {
            for (auto const& arm: node.arms)
            {
                auto closingArm = Closer { .name = "an arm that closes a value" };
                look(*arm.body, bindsOpenValue(*arm.pattern) ? &closingArm : closer);
            }
        }

        void lookInside(syntax::LetIn const& node, Closer* closer)
        {
            auto block = Closer { .name = ClosingBlock };
            look(*node.body, isLetUse(*node.definition) ? &block : closer);
        }

        void lookInside(syntax::Block const& node, Closer* closer)
        {
            auto const closes =
                std::ranges::any_of(node.statements, [](auto const& each) { return isLetUse(*each); });
            auto block = Closer { .name = ClosingBlock };
            for (auto const& statement: node.statements)
                std::visit([&](auto const& each) { lookInside(*statement, each, closes ? &block : closer); },
                           statement->node);
        }

        void lookInside(syntax::Stmt const& /*statement*/, syntax::ExprStmt const& node, Closer* closer)
        {
            look(*node.expr, closer);
        }

        void lookInside(syntax::Stmt const& /*statement*/, syntax::While const& node, Closer* closer)
        {
            look(*node.body, closer);
        }

        void lookInside(syntax::Stmt const& /*statement*/, syntax::For const& node, Closer* closer)
        {
            look(*node.body, closer);
        }

        void lookInside(syntax::Stmt const& statement, syntax::Yield const& /*node*/, Closer* closer)
        {
            if (closer != nullptr && !std::exchange(closer->isReported, true))
                _reports.error(statement.range,
                               std::format("'yield' cannot stand in {}", closer->name),
                               "open the value outside of the 'seq'");
        }

        template <typename Node>
        void lookInside(syntax::Stmt const& /*statement*/, Node const& /*node*/, Closer* /*closer*/)
        {
        }

        template <typename Node>
        void lookInside(Node const& /*node*/, Closer* /*closer*/)
        {
        }

        // }}}

        [[nodiscard]] static bool isLetUse(syntax::Stmt const& statement)
        {
            auto const* const let = std::get_if<syntax::Let>(&statement.node);
            return let != nullptr && let->kind == syntax::LetKind::Use;
        }

        /// @return Whether a pattern gives a name to a value that is closed at the end of its arm.
        [[nodiscard]] bool bindsOpenValue(syntax::Pattern const& pattern) const
        {
            auto isFound = false;
            syntax::forEachName(pattern, [&](syntax::Pattern const& name) {
                auto const* const type = typeOfNode(_input.file, name.id);
                isFound = isFound || (type != nullptr && mustBeClosed(_input.catalogue, *type));
            });
            return isFound;
        }

        RuleInput const& _input;
        Reports& _reports;
    };
} // namespace

void checkYields(RuleInput const& input, Reports& reports)
{
    auto rule = Yields { input, reports };
    rule.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
