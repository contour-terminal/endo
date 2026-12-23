// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <variant>

#include <frontend/check/ClosedResults.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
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
            auto closed = ClosedNames {};
            for (auto const& statement: node.statements)
                add(*statement, closed);
            check(expr, closed);
        }

        void found(syntax::Expr const& expr, syntax::LetIn const& node)
        {
            auto closed = ClosedNames {};
            add(*node.definition, closed);
            check(expr, closed);
        }

      private:
        void add(syntax::Stmt const& statement, ClosedNames& closed) const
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
        void check(syntax::Expr const& block, ClosedNames const& closed)
        {
            for (auto const& [range, name]: closedResultsOf(_file, block, closed))
                _reports.error(range,
                               std::format("'{}' is closed at the end of this block", name),
                               "write 'let manual', and close it in the caller");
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
