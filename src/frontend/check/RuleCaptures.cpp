// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <span>
#include <unordered_map>
#include <variant>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// What runs at another time than the lines around it.
    constexpr auto RunsLater = std::array { Surrounding::Function, Surrounding::Lazy, Surrounding::Seq };

    /// Finds the uses of a `let mut` in functions inside of its block.
    class CapturedVariables: public RuleWalk
    {
      public:
        CapturedVariables(ResolvedFile const& file, Reports& reports): _file { file }, _reports { reports } {}

        void found(syntax::Stmt const& /*statement*/, syntax::Let const& let)
        {
            if (let.kind != syntax::LetKind::Mutable)
                return;
            for (auto const& binding: let.bindings)
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& name) {
                    if (auto const* const local = localOf(name.id))
                        _variables.insert_or_assign(
                            local->local, Variable { .name = name.id, .functions = functionsAround() });
                });
        }

        /// Functions at the top level number their names from 0 again, so a name can replace a variable.
        void found(syntax::Pattern const& pattern, syntax::NamePattern const& /*node*/)
        {
            auto const* const local = localOf(pattern.id);
            auto const variable = local == nullptr ? _variables.end() : _variables.find(local->local);
            if (variable != _variables.end() && variable->second.name != pattern.id)
                _variables.erase(variable);
        }

        void found(syntax::Expr const& expr, syntax::Name const& name)
        {
            auto const* const local = localOf(expr.id);
            auto const variable = local == nullptr ? _variables.end() : _variables.find(local->local);
            if (variable == _variables.end() || functionsAround() <= variable->second.functions)
                return;
            _reports.error(
                expr.range,
                std::format("a function inside of its block cannot use the 'let mut' '{}'", name.name),
                "use a 'ref'");
            // One `ref` solves all uses.
            _variables.erase(variable);
        }

      private:
        /// A `let mut` that is no name of the top level.
        struct Variable
        {
            syntax::NodeId name {};       ///< The pattern that defines it.
            std::ptrdiff_t functions = 0; ///< How many functions are around that.
        };

        [[nodiscard]] LocalRef const* localOf(syntax::NodeId node) const
        {
            auto const target = _file.targets.find(node);
            return target == _file.targets.end() ? nullptr : std::get_if<LocalRef>(&target->second);
        }

        /// @return How many functions are around the current part.
        [[nodiscard]] std::ptrdiff_t functionsAround() const
        {
            return std::ranges::count_if(around(), [](Surrounding each) {
                return std::ranges::contains(std::span { RunsLater }, each);
            });
        }

        ResolvedFile const& _file;
        Reports& _reports;
        std::unordered_map<typedtree::LocalId, Variable> _variables; ///< Those defined so far.
    };
} // namespace

void checkCapturedVariables(RuleInput const& input, Reports& reports)
{
    auto rule = CapturedVariables { input.file.resolved, reports };
    rule.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
