// SPDX-License-Identifier: Apache-2.0
#include <type_traits>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>

namespace endo::frontend
{

namespace
{
    /// Finds values that must be closed and that nothing closes.
    class ClosedValues: public RuleWalk
    {
      public:
        ClosedValues(RuleInput const& input, Reports& reports): _input { input }, _reports { reports } {}

        void found(syntax::Stmt const& /*statement*/, syntax::Let const& let)
        {
            if (let.kind != syntax::LetKind::Plain && let.kind != syntax::LetKind::Mutable)
                return;
            for (auto const& binding: let.bindings)
                if (binding.parameters.empty())
                    check(*binding.target);
        }

      private:
        /// Checks the names in a pattern, and `_`, which loses the value.
        void check(syntax::Pattern const& pattern)
        {
            auto const* const type = typeOfNode(_input.file, pattern.id);
            if (type != nullptr && mustBeClosed(_input.catalogue, *type))
            {
                _reports.error(pattern.range,
                               "this value must be closed",
                               "write 'let use', or 'let manual' if something else closes it");
                return;
            }
            syntax::forEachChild(pattern, [&](auto const& child) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
                    check(child);
            });
        }

        RuleInput const& _input;
        Reports& _reports;
    };
} // namespace

void checkClosedValues(RuleInput const& input, Reports& reports)
{
    auto rule = ClosedValues { input, reports };
    rule.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
