// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/TypeConditions.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

bool hasCondition(syntax::TypeExpr const& type)
{
    if (std::holds_alternative<syntax::ConditionedType>(type.node))
        return true;
    auto found = false;
    syntax::forEachChild(type, [&](auto const& child) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::TypeExpr>)
            found = found || hasCondition(child);
    });
    return found;
}

TypeConditions conditionsOf(syntax::TypeDecl const& declaration)
{
    auto const isConditioned = [](syntax::FieldDecl const& field) {
        return hasCondition(*field.type);
    };
    auto result = TypeConditions {};
    if (declaration.condition && !isLifted(declaration))
        result.emplace();
    if (auto const* const alias = std::get_if<syntax::AliasDecl>(&declaration.definition);
        alias != nullptr && hasCondition(*alias->type))
        result.emplace();
    if (auto const* const record = std::get_if<syntax::RecordDecl>(&declaration.definition);
        record != nullptr && std::ranges::any_of(record->fields, isConditioned))
        result.emplace();
    if (auto const* const choice = std::get_if<syntax::UnionDecl>(&declaration.definition))
        for (auto const& each: choice->cases)
            if (std::ranges::any_of(each.parts, isConditioned))
                result.insert(each.name.name);
    return result;
}

bool isLifted(syntax::TypeDecl const& declaration)
{
    return declaration.lifting == syntax::Lifting::Done;
}

namespace
{
    /// See liftConditions().
    class Lifter
    {
      public:
        explicit Lifter(uint32_t& nodeCount): _nodeCount { nodeCount } {}

        void lift(std::vector<syntax::StmtPtr>& statements)
        {
            auto all = std::vector<syntax::StmtPtr> {};
            // Of two types with one name, only the first one counts.
            auto types = std::set<std::string> {};
            for (auto& statement: statements)
            {
                auto& node = statement->node;
                auto condition = syntax::StmtPtr {};
                if (auto* const type = std::get_if<syntax::TypeDecl>(&node))
                {
                    if (types.insert(type->name.name).second)
                        condition = functionOf(*type);
                }
                else if (auto* const module = std::get_if<syntax::ModuleDecl>(&node))
                {
                    lift(*module->body);
                }
                else if (auto* const let = std::get_if<syntax::Let>(&node))
                {
                    for (auto& binding: let->bindings)
                    {
                        lift(binding);
                        // What can be assigned to would need a check at each assignment.
                        if (let->kind != syntax::LetKind::Mutable)
                            liftOfValue(binding);
                    }
                }
                else if (auto* const property = std::get_if<syntax::PropertyDecl>(&node))
                {
                    for (auto& accessor: property->accessors)
                        lift(accessor.function);
                }
                all.push_back(std::move(statement));
                if (condition)
                    all.push_back(std::move(condition));
            }
            statements = std::move(all);
        }

      private:
        /// Looks at the statements of a block. Functions elsewhere in an expression keep their conditions.
        void lift(syntax::Expr& expr)
        {
            if (auto* const block = std::get_if<syntax::Block>(&expr.node))
                lift(block->statements);
        }

        void lift(syntax::Binding& binding)
        {
            lift(*binding.body);
            if (binding.parameters.empty())
                return;
            auto lifted = std::vector<syntax::Clause> {};
            for (auto& parameter: binding.parameters)
                if (parameter.type && parameter.kind == syntax::ParameterKind::Single
                    && std::holds_alternative<syntax::NamePattern>(parameter.pattern->node))
                    lift(parameter.type, syntax::ClauseKind::Requires, parameter.pattern->id, lifted);
            if (binding.type)
                lift(binding.type, syntax::ClauseKind::Ensures, binding.body->id, lifted);
            binding.clauses.conditions.insert(binding.clauses.conditions.begin(),
                                              std::make_move_iterator(lifted.begin()),
                                              std::make_move_iterator(lifted.end()));
        }

        /// The condition in the type of a value is an `ensures` of its definition.
        static void liftOfValue(syntax::Binding& binding)
        {
            if (!binding.parameters.empty() || !binding.type
                || !std::holds_alternative<syntax::NamePattern>(binding.target->node))
                return;
            auto lifted = std::vector<syntax::Clause> {};
            lift(binding.type, syntax::ClauseKind::Ensures, binding.body->id, lifted);
            std::ranges::move(lifted, std::back_inserter(binding.clauses.conditions));
        }

        static void lift(syntax::TypePtr& type,
                         syntax::ClauseKind kind,
                         syntax::NodeId self,
                         std::vector<syntax::Clause>& clauses)
        {
            while (auto* const conditioned = std::get_if<syntax::ConditionedType>(&type->node))
            {
                auto const range = type->range;
                clauses.push_back({ .range = range,
                                    .kind = kind,
                                    .condition = std::move(conditioned->condition),
                                    .self = self });
                auto base = std::move(conditioned->base);
                type = std::move(base);
            }
        }

        /// @return The function for the condition of a type; null if it has none, or value parameters, of
        /// which a
        ///         running program knows nothing.
        [[nodiscard]] syntax::StmtPtr functionOf(syntax::TypeDecl& type)
        {
            if (!type.condition || isLifted(type)
                || std::ranges::any_of(
                    type.parameters, [](syntax::TypeParameter const& each) { return each.type != nullptr; }))
                return nullptr;
            auto const range = type.condition->range;
            auto condition =
                std::exchange(type.condition, make<syntax::Expr>(range, syntax::BoolLit { .value = true }));
            type.lifting = syntax::Lifting::Done;
            auto arguments = std::vector<syntax::TypePtr> {};
            for (auto const& parameter: type.parameters)
                arguments.push_back(
                    make<syntax::TypeExpr>(range, syntax::TickType { .name = parameter.name }));

            auto parameters = std::vector<syntax::Parameter> {};
            parameters.push_back(
                { .range = range,
                  .kind = syntax::ParameterKind::Single,
                  .pattern = make<syntax::Pattern>(range, syntax::NamePattern { "self" }),
                  .type = make<syntax::TypeExpr>(
                      range,
                      syntax::NamedType { .name = type.name.name, .arguments = std::move(arguments) }) });
            auto bindings = std::vector<syntax::Binding> {};
            bindings.push_back(
                { .range = range,
                  .target = make<syntax::Pattern>(
                      type.name.range, syntax::NamePattern { typedtree::conditionName(type.name.name) }),
                  .parameters = std::move(parameters),
                  .type =
                      make<syntax::TypeExpr>(range, syntax::NamedType { .name = "bool", .arguments = {} }),
                  .clauses = {},
                  .body = std::move(condition),
                  .head = range,
                  .equals = range,
                  .purpose = syntax::BindingPurpose::Condition });
            return make<syntax::Stmt>(range,
                                      syntax::Let { .visibility = syntax::Visibility::Plain,
                                                    .kind = syntax::LetKind::Plain,
                                                    .recursion = syntax::Recursion::None,
                                                    .bindings = std::move(bindings) });
        }

        template <typename Tree, typename Node>
        [[nodiscard]] std::unique_ptr<Tree> make(SourceRange range, Node node)
        {
            auto const id = syntax::NodeId { _nodeCount++ };
            return std::make_unique<Tree>(
                Tree { .id = id, .range = range, .height = 1, .node = std::move(node) });
        }

        uint32_t& _nodeCount;
    };
} // namespace

void liftConditions(syntax::File& file)
{
    Lifter { file.nodeCount }.lift(file.statements);
}

} // namespace endo::frontend
