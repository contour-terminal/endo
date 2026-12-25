// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <type_traits>
#include <variant>

#include <frontend/check/RuleParts.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

namespace
{
    using Names = std::set<std::string, std::less<>>;

    /// Goes through a file and knows which value parameters are given at each place.
    class ValueParameterWalk
    {
      public:
        /// Both must outlive this object.
        ValueParameterWalk(RuleInput const& input, Reports& reports): _input { input }, _reports { reports }
        {
            for (auto const& binding: input.file.resolved.bindings)
                if (typedtree::isConditionName(binding.name))
                    _functions.insert(binding.name);
        }

        void visitAll()
        {
            for (auto const& statement: _input.file.resolved.file.statements)
                visit(*statement, {});
        }

      private:
        template <typename Node>
        void visit(Node const& node, Names const& known)
        {
            // Types have no values that are computed here, see syntax::ValueFulfils.
            if constexpr (std::is_same_v<Node, syntax::TypeExpr>)
            {
                if (auto const* const named = std::get_if<syntax::NamedType>(&node.node);
                    named != nullptr && named->condition == syntax::ValueCondition::None && isForgotten(node))
                    _reports.error(node.range,
                                   std::format("the condition of '{}' is not checked here", named->name),
                                   "this is a mistake in endo; please report it");
                visitChildren(node, known);
            }
            if constexpr (std::is_same_v<Node, syntax::Pattern>)
                visitChildren(node, known);
            if constexpr (std::is_same_v<Node, syntax::Stmt>)
            {
                if (std::holds_alternative<syntax::TypeDecl>(node.node))
                    return;
                if (auto const* const let = std::get_if<syntax::Let>(&node.node))
                {
                    for (auto const& binding: let->bindings)
                        visitFunction(binding, known);
                    return;
                }
                if (auto const* const property = std::get_if<syntax::PropertyDecl>(&node.node))
                {
                    for (auto const& accessor: property->accessors)
                        visitFunction(accessor.function, known);
                    return;
                }
                visitChildren(node, known);
            }
            if constexpr (std::is_same_v<Node, syntax::Expr>)
            {
                if (auto const* const lambda = std::get_if<syntax::Lambda>(&node.node))
                    visitFunction(*lambda, known);
                else if (auto const* const parameter = std::get_if<syntax::ValueParameter>(&node.node);
                         parameter != nullptr && !known.contains(parameter->name))
                    _reports.error(
                        node.range,
                        std::format("nothing here says what '{} is", parameter->name),
                        std::format(
                            "take a value of a type with an equation for it, such as length self == '{}",
                            parameter->name));
                else
                    visitChildren(node, known);
            }
        }

        template <typename Node>
        void visitChildren(Node const& node, Names const& known)
        {
            syntax::forEachChild(node, [&](auto const& child) { visit(child, known); });
        }

        template <typename Function>
        void visitFunction(Function const& function, Names known)
        {
            for (auto const& parameter: function.parameters)
                addValues(parameter, known);
            visitChildren(function, known);
        }

        /// Adds the value parameters that somebody can compute from a parameter. The lowering finds them in
        /// the same way.
        void addValues(syntax::Parameter const& parameter, Names& known) const
        {
            auto const* const name = std::get_if<syntax::NamePattern>(&parameter.pattern->node);
            if (name == nullptr || parameter.passing == syntax::Passing::Change)
                return;
            if (name->name.starts_with("'"))
            {
                known.insert(name->name.substr(1)); // Of a function that liftConditions() has made.
                return;
            }
            auto const* const type =
                parameter.type ? std::get_if<syntax::NamedType>(&parameter.type->node) : nullptr;
            if (type == nullptr || type->condition != syntax::ValueCondition::Taken)
                return;
            auto const target = _input.file.resolved.targets.find(parameter.type->id);
            auto const* const of = target == _input.file.resolved.targets.end()
                                       ? nullptr
                                       : std::get_if<TypeRef>(&target->second);
            if (of == nullptr)
                return;
            for (auto const& [index, argument]: std::views::enumerate(type->arguments))
                if (auto const* const tick = std::get_if<syntax::TickType>(&argument->node);
                    tick != nullptr
                    && hasFunction(*of, typedtree::conditionName(std::format("{}.'{}", of->name, index))))
                    known.insert(tick->name);
        }

        /// @return Whether a type of another file has a condition that depends on values. Each use of one has
        ///         to be marked by liftConditions(), so that nobody relies on what nothing checks.
        [[nodiscard]] bool isForgotten(syntax::TypeExpr const& type) const
        {
            auto const target = _input.file.resolved.targets.find(type.id);
            auto const* const of = target == _input.file.resolved.targets.end()
                                       ? nullptr
                                       : std::get_if<TypeRef>(&target->second);
            return of != nullptr
                   && std::ranges::any_of(_input.imported | std::views::values, [&](auto const& module) {
                          auto const known = module->types.find(of->name);
                          return module->name == of->module && known != module->types.end()
                                 && std::ranges::contains(known->second.parameters, ParameterKind::Value)
                                 && module->values.contains(typedtree::conditionName(of->name));
                      });
        }

        [[nodiscard]] bool hasFunction(TypeRef const& type, std::string const& function) const
        {
            if (type.module.empty())
                return _functions.contains(function);
            return std::ranges::any_of(_input.imported | std::views::values, [&](auto const& module) {
                return module->name == type.module && module->values.contains(function);
            });
        }

        RuleInput const& _input;
        Reports& _reports;
        Names _functions; ///< Those that liftConditions() has made.
    };
} // namespace

void checkValueParameters(RuleInput const& input, Reports& reports)
{
    ValueParameterWalk { input, reports }.visitAll();
}

} // namespace endo::frontend
