// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// What runs at another time than the lines around it.
    constexpr auto RunsLater =
        std::array { Surrounding::Function, Surrounding::Comprehension, Surrounding::Lazy, Surrounding::Seq };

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
                        _variables.insert_or_assign(local->local,
                                                    Variable { .name = name.id,
                                                               .functions = std::ssize(functionsAround()),
                                                               .use = {} });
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
            if (variable == _variables.end())
                return;
            auto const inside = functionsAround() | std::views::drop(variable->second.functions);
            if (inside.empty())
                return;
            // One change solves all uses, so they are one error.
            auto& use = variable->second.use;
            if (!use)
            {
                auto const isFunction = std::ranges::any_of(
                    inside, [](Surrounding each) { return each != Surrounding::Comprehension; });
                use = _uses.size();
                _uses.push_back({ .range = expr.range,
                                  .name = name.name,
                                  .user = isFunction ? "a function inside of its block" : "a comprehension",
                                  .isRead = !isFunction });
            }
            if (_written.contains(expr.id))
                _uses[*use].isRead = false;
        }

        void found(syntax::Expr const& /*expr*/, syntax::Binary const& node)
        {
            if (node.op == syntax::BinaryOp::Assign)
                _written.insert(node.left->id);
        }

        /// Reports what was found. Call it at the end.
        void finish()
        {
            for (auto const& use: _uses)
                _reports.error(use.range,
                               std::format("{} cannot use the 'let mut' '{}'", use.user, use.name),
                               use.isRead ? "read it into a 'let' before" : "use a 'ref'");
        }

      private:
        /// A `let mut` that is no name of the top level.
        struct Variable
        {
            syntax::NodeId name {};         ///< The pattern that defines it.
            std::ptrdiff_t functions = 0;   ///< How many functions are around that.
            std::optional<std::size_t> use; ///< Its index in `_uses`, if a function uses it.
        };

        /// The first use of a variable in a function.
        struct Use
        {
            SourceRange range;
            std::string_view name; ///< The variable.
            std::string_view user; ///< What uses it.
            bool isRead = false;   ///< Whether all that is done is to read it in comprehensions.
        };

        [[nodiscard]] LocalRef const* localOf(syntax::NodeId node) const
        {
            auto const target = _file.targets.find(node);
            return target == _file.targets.end() ? nullptr : std::get_if<LocalRef>(&target->second);
        }

        /// @return The functions around the current part, the outermost first.
        [[nodiscard]] std::vector<Surrounding> functionsAround() const
        {
            return around() | std::views::filter([](Surrounding each) {
                       return std::ranges::contains(std::span { RunsLater }, each);
                   })
                   | std::ranges::to<std::vector>();
        }

        ResolvedFile const& _file;
        Reports& _reports;
        std::unordered_map<typedtree::LocalId, Variable> _variables; ///< Those defined so far.
        std::vector<Use> _uses;
        std::unordered_set<syntax::NodeId> _written; ///< The names in front of a `<-`.
    };
} // namespace

void checkCapturedVariables(RuleInput const& input, Reports& reports)
{
    auto rule = CapturedVariables { input.file.resolved, reports };
    rule.visitAll(input.file.resolved.file);
    rule.finish();
}

} // namespace endo::frontend
