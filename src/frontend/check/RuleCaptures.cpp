// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <unordered_map>
#include <variant>

#include <frontend/SourcePosition.hpp>
#include <frontend/check/OwnTypes.hpp>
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
        CapturedVariables(RuleInput const& input, Reports& reports):
            _file { input.file.resolved }, _input { input }, _ownTypes { input }, _reports { reports }
        {
        }

        void found(syntax::Stmt const& /*statement*/, syntax::Let const& let)
        {
            for (auto const& binding: let.bindings)
                addChanged(binding.parameters);
            if (let.kind != syntax::LetKind::Mutable)
                return;
            for (auto const& binding: let.bindings)
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& name) {
                    if (auto const* const local = localOf(name.id))
                        _variables.insert_or_assign(
                            local->local, Variable { .name = name.id, .functions = functionsAround() });
                });
        }

        void found(syntax::Expr const& expr, syntax::Lambda const& lambda)
        {
            addChanged(lambda.parameters);
            if (lambda.purpose == syntax::LambdaPurpose::Element)
                _element = expr.range;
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
            if (_element && startOf(*_element) <= startOf(expr.range)
                && endOf(expr.range) <= endOf(*_element))
                _reports.error(
                    expr.range,
                    std::format("the condition of an element cannot use the variable '{}'", name.name),
                    "keep its value in a 'let' in front of it, and use that");
            else
                _reports.error(
                    expr.range,
                    std::format("a function inside of its block cannot use the variable '{}'", name.name),
                    (variable->second.isLent || isOwned(variable->second.name))
                        ? "change it in a 'for' loop, or give it to a function with 'mut'"
                        : "use a 'ref'");
            // One `ref` solves all uses.
            _variables.erase(variable);
        }

      private:
        /// A parameter with `mut` is a variable of the function.
        void addChanged(std::span<syntax::Parameter const> parameters)
        {
            for (auto const& each: parameters)
                if (auto const* const local =
                        each.passing == syntax::Passing::Change ? localOf(each.pattern->id) : nullptr)
                    _variables.insert_or_assign(local->local,
                                                Variable { .name = each.pattern->id,
                                                           .functions = functionsAround() + 1,
                                                           .isLent = true });
        }

        /// A `let mut` that is no name of the top level.
        struct Variable
        {
            syntax::NodeId name {};       ///< The pattern that defines it.
            std::ptrdiff_t functions = 0; ///< How many functions are around that.
            bool isLent = false;          ///< Whether it is a parameter with `mut`, which is no `ref`.
        };

        /// @return Whether a name has a value with one owner, which no `ref` can hold.
        [[nodiscard]] bool isOwned(syntax::NodeId name) const
        {
            auto const type = _input.file.typeOf.find(name);
            return type != _input.file.typeOf.end() && _ownTypes(_input.file.types[type->second]);
        }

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
        RuleInput const& _input;
        OwnTypes _ownTypes;
        Reports& _reports;
        std::unordered_map<typedtree::LocalId, Variable> _variables; ///< Those defined so far.
        /// The last condition of an element so far. For the program it is no function.
        std::optional<SourceRange> _element;
    };
} // namespace

void checkCapturedVariables(RuleInput const& input, Reports& reports)
{
    auto rule = CapturedVariables { input, reports };
    rule.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
