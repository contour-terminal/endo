// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <memory>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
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
    /// Who can assign to the `let mut`s among some statements.
    enum class Variables : uint8_t
    {
        OfThisFile,
        OfOthersToo, ///< Files that know nothing of the condition.
    };

    /// The type of the language whose elements can have conditions.
    constexpr auto ListName = std::string_view { "list" };

    /// What `list` means in a file.
    enum class ListType : uint8_t
    {
        OfTheLanguage,
        OfTheProgram, ///< The file declares a type with this name, of whose elements nobody knows anything.
    };

    [[nodiscard]] ListType listTypeIn(std::span<syntax::StmtPtr const> statements)
    {
        auto const isDeclared = std::ranges::any_of(statements, [](syntax::StmtPtr const& statement) {
            if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
                return type->name.name == ListName;
            auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node);
            auto const* const block =
                module == nullptr ? nullptr : std::get_if<syntax::Block>(&module->body->node);
            return block != nullptr && listTypeIn(block->statements) == ListType::OfTheProgram;
        });
        return isDeclared ? ListType::OfTheProgram : ListType::OfTheLanguage;
    }

    /// See liftConditions().
    class Lifter
    {
      public:
        Lifter(uint32_t& nodeCount, ListType lists): _nodeCount { nodeCount }, _lists { lists } {}

        void lift(std::vector<syntax::StmtPtr>& statements, Variables variables)
        {
            auto all = std::vector<syntax::StmtPtr> {};
            // Of two types with one name, only the first one counts.
            auto types = std::set<std::string> {};
            for (auto& statement: statements)
            {
                auto conditions = std::vector<syntax::StmtPtr> {};
                if (auto* const type = std::get_if<syntax::TypeDecl>(&statement->node))
                {
                    if (types.insert(type->name.name).second)
                        conditions = functionsOf(*type);
                    for (auto const& condition: conditions)
                        lift(*condition, variables);
                }
                else
                {
                    lift(*statement, variables);
                }
                all.push_back(std::move(statement));
                std::ranges::move(conditions, std::back_inserter(all));
            }
            statements = std::move(all);
        }

      private:
        void lift(syntax::Stmt& statement, Variables variables)
        {
            if (auto* const module = std::get_if<syntax::ModuleDecl>(&statement.node))
            {
                if (auto* const block = std::get_if<syntax::Block>(&module->body->node))
                    lift(block->statements, variables);
                return;
            }
            if (auto* const let = std::get_if<syntax::Let>(&statement.node))
                for (auto& binding: let->bindings)
                {
                    lift(binding);
                    if (let->kind != syntax::LetKind::Mutable || variables == Variables::OfThisFile)
                        liftOfValue(binding);
                }
            else if (auto* const property = std::get_if<syntax::PropertyDecl>(&statement.node))
                for (auto& accessor: property->accessors)
                    lift(accessor.function);
            liftBelow(statement);
        }

        void lift(syntax::Expr& expr)
        {
            if (auto* const block = std::get_if<syntax::Block>(&expr.node))
            {
                lift(block->statements, Variables::OfThisFile);
                return;
            }
            if (auto* const lambda = std::get_if<syntax::Lambda>(&expr.node))
                lift(lambda->parameters, lambda->type, *lambda->body, lambda->clauses);
            liftBelow(expr);
        }

        /// Looks at the statements and expressions in one.
        template <typename Node>
        void liftBelow(Node& node)
        {
            syntax::forEachChild(node, [&]<typename Child>(Child& child) {
                if constexpr (std::is_same_v<Child, syntax::Stmt>)
                    lift(child, Variables::OfThisFile);
                else if constexpr (std::is_same_v<Child, syntax::Expr>)
                    lift(child);
            });
        }

        void lift(syntax::Binding& binding)
        {
            if (!binding.parameters.empty())
                lift(binding.parameters, binding.type, *binding.body, binding.clauses);
        }

        /// Makes clauses of what the types of a function ask for.
        void lift(std::vector<syntax::Parameter>& parameters,
                  syntax::TypePtr& result,
                  syntax::Expr const& body,
                  syntax::Clauses& clauses)
        {
            auto lifted = std::vector<syntax::Clause> {};
            for (auto& parameter: parameters)
                if (parameter.type && parameter.kind == syntax::ParameterKind::Single
                    && std::holds_alternative<syntax::NamePattern>(parameter.pattern->node))
                    lift(parameter.type, syntax::ClauseKind::Requires, parameter.pattern->id, lifted);
            if (result)
                lift(result, syntax::ClauseKind::Ensures, body.id, lifted);
            clauses.conditions.insert(clauses.conditions.begin(),
                                      std::make_move_iterator(lifted.begin()),
                                      std::make_move_iterator(lifted.end()));
        }

        /// The condition in the type of a value is an `ensures` of its definition.
        void liftOfValue(syntax::Binding& binding)
        {
            if (!binding.parameters.empty() || !binding.type
                || !std::holds_alternative<syntax::NamePattern>(binding.target->node))
                return;
            auto lifted = std::vector<syntax::Clause> {};
            lift(binding.type, syntax::ClauseKind::Ensures, binding.body->id, lifted);
            std::ranges::move(lifted, std::back_inserter(binding.clauses.conditions));
        }

        void lift(syntax::TypePtr& type,
                  syntax::ClauseKind kind,
                  syntax::NodeId self,
                  std::vector<syntax::Clause>& clauses)
        {
            for (auto& [range, condition]: takeConditions(type))
                clauses.push_back(
                    { .range = range, .kind = kind, .condition = std::move(condition), .self = self });
        }

        /// A condition that was taken out of a type.
        struct Taken
        {
            SourceRange range;         ///< The part of the type that it is about, with the condition.
            syntax::ExprPtr condition; ///< The condition; `self` is the whole value.
        };

        /// Takes the conditions out of a type: those directly at it, and those of its elements if it is a
        /// list.
        /// @return They, in the order in which they are looked at. A condition can count on those of the
        /// parts
        ///         and on those in front of it.
        [[nodiscard]] std::vector<Taken> takeConditions(syntax::TypePtr& type)
        {
            auto const range = type->range;
            if (auto* const conditioned = std::get_if<syntax::ConditionedType>(&type->node))
            {
                auto taken = takeConditions(conditioned->base);
                taken.push_back({ .range = range, .condition = std::move(conditioned->condition) });
                auto base = std::move(conditioned->base);
                type = std::move(base);
                return taken;
            }
            auto* const named = std::get_if<syntax::NamedType>(&type->node);
            if (named == nullptr || _lists == ListType::OfTheProgram || named->name != ListName
                || named->arguments.size() != 1)
                return {};
            auto taken = takeConditions(named->arguments.front());
            for (auto& [place, condition]: taken)
            {
                condition = forEachElement(std::move(condition));
                place = range;
            }
            return taken;
        }

        /// @param condition What holds for `self`, an element.
        /// @return `self |> forall (fun self -> condition)`, with the `forall` of the library, whatever the
        ///         program calls so. In this order, the type of the list tells that of the element. The names
        ///         that nobody has written take no place in the source.
        [[nodiscard]] syntax::ExprPtr forEachElement(syntax::ExprPtr condition)
        {
            auto const range = condition->range;
            auto start = range;
            start.endLine = start.line;
            start.endColumn = start.column;
            auto parameters = std::vector<syntax::Parameter> {};
            parameters.push_back({ .range = start,
                                   .kind = syntax::ParameterKind::Single,
                                   .pattern = make<syntax::Pattern>(start, syntax::NamePattern { "self" }),
                                   .type = nullptr });
            auto arguments = std::vector<syntax::ExprPtr> {};
            arguments.push_back(
                make<syntax::Expr>(range,
                                   syntax::Lambda { .parameters = std::move(parameters),
                                                    .type = nullptr,
                                                    .clauses = {},
                                                    .body = std::move(condition),
                                                    .purpose = syntax::LambdaPurpose::Element }));
            auto call = make<syntax::Expr>(
                range,
                syntax::Call { .callee = make<syntax::Expr>(start, syntax::BuiltinName { "forall" }),
                               .arguments = std::move(arguments) });
            return binary(syntax::BinaryOp::Pipe,
                          make<syntax::Expr>(start, syntax::Name { "self" }),
                          std::move(call),
                          range);
        }

        /// @param last One more condition; can be null.
        /// @return One condition for all of them; null if there is none.
        [[nodiscard]] syntax::ExprPtr allOf(std::vector<Taken> taken, syntax::ExprPtr last, SourceRange range)
        {
            auto all = syntax::ExprPtr {};
            auto const add = [&](syntax::ExprPtr condition) {
                all = all == nullptr
                          ? std::move(condition)
                          : binary(syntax::BinaryOp::And, std::move(all), std::move(condition), range);
            };
            for (auto& each: taken)
                add(std::move(each.condition));
            if (last != nullptr)
                add(std::move(last));
            return all;
        }

        [[nodiscard]] syntax::ExprPtr binary(syntax::BinaryOp op,
                                             syntax::ExprPtr left,
                                             syntax::ExprPtr right,
                                             SourceRange range)
        {
            return make<syntax::Expr>(
                range, syntax::Binary { .op = op, .left = std::move(left), .right = std::move(right) });
        }

        /// @return The functions for the conditions of a type and of its fields. None if it has value
        /// parameters, of
        ///         which a running program knows nothing.
        [[nodiscard]] std::vector<syntax::StmtPtr> functionsOf(syntax::TypeDecl& type)
        {
            auto functions = std::vector<syntax::StmtPtr> {};
            if (std::ranges::any_of(type.parameters,
                                    [](syntax::TypeParameter const& each) { return each.type != nullptr; }))
                return functions;
            // Those of the fields come first, as their values are there before the whole one is.
            addFields(type, functions);
            if (!type.condition || isLifted(type))
                return functions;
            auto const range = type.condition->range;
            auto condition =
                std::exchange(type.condition, make<syntax::Expr>(range, syntax::BoolLit { .value = true }));
            type.lifting = syntax::Lifting::Done;
            if (auto* const alias = std::get_if<syntax::AliasDecl>(&type.definition))
                condition = allOf(takeConditions(alias->type), std::move(condition), range);
            auto arguments = std::vector<syntax::TypePtr> {};
            for (auto const& parameter: type.parameters)
                arguments.push_back(
                    make<syntax::TypeExpr>(range, syntax::TickType { .name = parameter.name }));
            auto self = make<syntax::TypeExpr>(
                range, syntax::NamedType { .name = type.name.name, .arguments = std::move(arguments) });
            functions.push_back(
                functionFor(type.name.name, type.name.range, std::move(self), std::move(condition)));
            return functions;
        }

        /// Adds the functions for the conditions in the types of fields and of the parts of cases. None is
        /// for a field whose type has a parameter of the whole type in it, so they are not generic.
        void addFields(syntax::TypeDecl& type, std::vector<syntax::StmtPtr>& functions)
        {
            auto const add = [&](std::string const& name, syntax::FieldDecl& field) {
                auto self = field.type ? copyOf(*field.type) : nullptr;
                if (self == nullptr)
                    return;
                auto const range = field.type->range;
                auto all = allOf(takeConditions(field.type), nullptr, range);
                if (all != nullptr)
                    functions.push_back(functionFor(name, range, std::move(self), std::move(all)));
            };
            auto const& name = type.name.name;
            if (auto* const record = std::get_if<syntax::RecordDecl>(&type.definition))
                for (auto& field: record->fields)
                    add(std::format("{}.{}", name, field.name), field);
            if (auto* const choice = std::get_if<syntax::UnionDecl>(&type.definition))
                for (auto& each: choice->cases)
                    for (auto const index: std::views::iota(std::size_t { 0 }, each.parts.size()))
                        add(std::format("{}.{}.{}", name, each.name.name, index), each.parts[index]);
        }

        /// @return The same type once more, without its conditions; null if it is made of more than names,
        /// such as one with a type variable.
        [[nodiscard]] syntax::TypePtr copyOf(syntax::TypeExpr const& type)
        {
            if (auto const* const conditioned = std::get_if<syntax::ConditionedType>(&type.node))
                return copyOf(*conditioned->base);
            auto const* const named = std::get_if<syntax::NamedType>(&type.node);
            if (named == nullptr)
                return nullptr;
            auto arguments = std::vector<syntax::TypePtr> {};
            for (auto const& argument: named->arguments)
            {
                arguments.push_back(copyOf(*argument));
                if (arguments.back() == nullptr)
                    return nullptr;
            }
            return make<syntax::TypeExpr>(
                type.range, syntax::NamedType { .name = named->name, .arguments = std::move(arguments) });
        }

        /// @param type What the condition belongs to, see typedtree::conditionName().
        /// @param place Where that is named.
        /// @param self The type of `self`.
        [[nodiscard]] syntax::StmtPtr functionFor(std::string const& type,
                                                  SourceRange place,
                                                  syntax::TypePtr self,
                                                  syntax::ExprPtr condition)
        {
            auto const range = condition->range;
            auto parameters = std::vector<syntax::Parameter> {};
            parameters.push_back({ .range = range,
                                   .kind = syntax::ParameterKind::Single,
                                   .pattern = make<syntax::Pattern>(range, syntax::NamePattern { "self" }),
                                   .type = std::move(self) });
            auto bindings = std::vector<syntax::Binding> {};
            bindings.push_back(
                { .range = range,
                  .target =
                      make<syntax::Pattern>(place, syntax::NamePattern { typedtree::conditionName(type) }),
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
        ListType _lists;
    };
} // namespace

void liftConditions(syntax::File& file, typedtree::FileKind kind)
{
    auto const variables =
        kind == typedtree::FileKind::Script ? Variables::OfThisFile : Variables::OfOthersToo;
    Lifter { file.nodeCount, listTypeIn(file.statements) }.lift(file.statements, variables);
}

} // namespace endo::frontend
