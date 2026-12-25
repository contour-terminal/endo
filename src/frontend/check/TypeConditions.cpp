// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <functional>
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

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/TypeConditions.hpp>
#include <frontend/syntax/LostNames.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend
{

bool hasCondition(syntax::TypeExpr const& type)
{
    if (std::holds_alternative<syntax::ConditionedType>(type.node))
        return true;
    if (auto const* const named = std::get_if<syntax::NamedType>(&type.node);
        named != nullptr && named->condition == syntax::ValueCondition::Open)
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
    /// @return The start of a range, for names that nobody has written: they take no place in the source.
    [[nodiscard]] SourceRange nowhere(SourceRange range)
    {
        range.endLine = range.line;
        range.endColumn = range.column;
        return range;
    }

    /// Where some statements stand.
    enum class Level : uint8_t
    {
        Inside, ///< In a function or another block.
        Top,    ///< At the top level of a file or an inline module.
    };

    /// Who can assign to the `let mut`s among some statements.
    enum class Variables : uint8_t
    {
        OfThisFile,
        OfOthersToo, ///< Files that know nothing of the condition.
    };

    /// The names of the language that stand in the functions for conditions of parts, unless a file declares
    /// them itself.
    constexpr auto ListName = std::string_view { "list" };
    constexpr auto OptionName = std::string_view { "option" };
    constexpr auto ResultName = std::string_view { "result" };

    /// The cases of the language that hold a value, by their types and the arguments of these.
    struct CaseOfArgument
    {
        std::string_view type;
        std::size_t argument = 0;
        std::string_view name;
    };

    constexpr auto Cases = std::to_array<CaseOfArgument>({
        { .type = OptionName, .argument = 0, .name = "Some" },
        { .type = ResultName, .argument = 0, .name = "Ok" },
        { .type = ResultName, .argument = 1, .name = "Error" },
    });

    /// The types and cases that a file declares.
    using DeclaredNames = std::set<std::string, std::less<>>;

    void addDeclared(std::span<syntax::StmtPtr const> statements, DeclaredNames& names)
    {
        for (auto const& statement: statements)
        {
            if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
            {
                names.insert(type->name.name);
                if (auto const* const choice = std::get_if<syntax::UnionDecl>(&type->definition))
                    for (auto const& each: choice->cases)
                        names.insert(each.name.name);
            }
            else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
            {
                if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                    addDeclared(block->statements, names);
            }
        }
    }

    /// @return Whether a type depends on values.
    [[nodiscard]] bool hasValues(syntax::TypeDecl const& type)
    {
        return std::ranges::any_of(type.parameters,
                                   [](syntax::TypeParameter const& each) { return each.type != nullptr; });
    }

    /// Adds the types among some statements whose condition depends on values.
    void addValueTypes(std::span<syntax::StmtPtr const> statements, ValueTypes& types)
    {
        for (auto const& statement: statements)
        {
            if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
            {
                if (!hasValues(*type) || conditionsOf(*type).empty())
                    continue;
                auto kinds = std::vector<ParameterKind> {};
                for (auto const& parameter: type->parameters)
                    kinds.push_back(parameter.type == nullptr ? ParameterKind::Type : ParameterKind::Value);
                types.insert_or_assign(type->name.name, std::move(kinds));
            }
            else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
            {
                if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                    addValueTypes(block->statements, types);
            }
        }
    }

    /// Marks each use of a type whose condition depends on values.
    /// @param types Those that are known; gets those of earlier commands that are used.
    template <typename Node>
    void openValueTypes(Node& node, ValueTypes& types, FindParameters const& earlier)
    {
        if constexpr (std::is_same_v<Node, syntax::TypeExpr>)
            if (auto* const named = std::get_if<syntax::NamedType>(&node.node))
            {
                auto const name = std::string_view { named->name }.substr(named->name.rfind('.') + 1);
                if (earlier && !named->arguments.empty() && !types.contains(name))
                    if (auto kinds = earlier(named->name); std::ranges::contains(kinds, ParameterKind::Value))
                        types.emplace(name, std::move(kinds));
                if (auto const known = types.find(name);
                    known != types.end() && known->second.size() == named->arguments.size())
                    named->condition = syntax::ValueCondition::Open;
            }
        syntax::forEachChild(node, [&](auto& child) { openValueTypes(child, types, earlier); });
    }

    /// See liftConditions().
    class Lifter
    {
      public:
        /// @param declared What the file declares; must outlive this object.
        /// @param types The types whose condition depends on values; must outlive this object.
        /// @param below Those among them that the file declares. Only what stands below one can use its
        ///              condition.
        Lifter(uint32_t& nodeCount,
               DeclaredNames const& declared,
               ValueTypes const& types,
               DeclaredNames below):
            _nodeCount { nodeCount }, _declared { declared }, _types { types }, _below { std::move(below) }
        {
        }

        void lift(std::vector<syntax::StmtPtr>& statements, Variables variables, Level level)
        {
            auto all = std::vector<syntax::StmtPtr> {};
            // Of two types with one name, only the first one counts.
            auto types = std::set<std::string> {};
            auto const variablesOfOthers =
                variables == Variables::OfOthersToo ? variablesIn(statements) : std::map<std::string, int> {};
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
                    if (auto condition = functionOfVariable(*statement, variablesOfOthers))
                    {
                        lift(*condition, variables);
                        all.push_back(std::move(condition));
                    }
                    if (level == Level::Top)
                        for (auto& condition: functionsOfParameters(*statement))
                        {
                            lift(*condition, variables);
                            all.push_back(std::move(condition));
                        }
                    lift(*statement, variables);
                }
                all.push_back(std::move(statement));
                std::ranges::move(conditions, std::back_inserter(all));
            }
            statements = std::move(all);
        }

      private:
        /// @return How often each name is defined with `let mut` among some statements.
        [[nodiscard]] static std::map<std::string, int> variablesIn(
            std::span<syntax::StmtPtr const> statements)
        {
            auto names = std::map<std::string, int> {};
            for (auto const& statement: statements)
                if (auto const* const let = std::get_if<syntax::Let>(&statement->node))
                    for (auto const& binding: let->bindings)
                        syntax::forEachName(*binding.target, [&](syntax::Pattern const& each) {
                            ++names[std::get<syntax::NamePattern>(each.node).name];
                        });
            return names;
        }

        /// Moves the condition of a variable that others can assign to into a function, so that they can
        /// check it, see typedtree::conditionOfVariable(). In the type, a call of it stands instead.
        /// @param variables How often each name is defined. Of one with several definitions, nobody could
        /// tell
        ///                  whose the function is, so their conditions stay where they are.
        /// @return The function; null if there is none.
        [[nodiscard]] syntax::StmtPtr functionOfVariable(syntax::Stmt& statement,
                                                         std::map<std::string, int> const& variables)
        {
            auto* const let = std::get_if<syntax::Let>(&statement.node);
            if (let == nullptr || let->kind != syntax::LetKind::Mutable || let->bindings.size() != 1)
                return nullptr;
            auto& binding = let->bindings.front();
            auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
            if (name == nullptr || !binding.type || !binding.parameters.empty()
                || !hasCondition(*binding.type))
                return nullptr;
            auto const known = variables.find(name->name);
            if (known == variables.end() || known->second != 1)
                return nullptr;
            auto self = copyOf(*binding.type);
            if (self == nullptr)
                return nullptr;
            auto const range = binding.type->range;
            auto all = allOf(takeConditions(binding.type), nullptr, range);
            if (all == nullptr)
                return nullptr;
            auto const function = typedtree::conditionOfVariable(name->name);
            auto arguments = std::vector<syntax::ExprPtr> {};
            arguments.push_back(make<syntax::Expr>(nowhere(range), syntax::Name { "self" }));
            auto call = make<syntax::Expr>(
                range,
                syntax::Call { .callee = make<syntax::Expr>(
                                   nowhere(range), syntax::Name { typedtree::conditionName(function) }),
                               .arguments = std::move(arguments) });
            binding.type = make<syntax::TypeExpr>(
                range,
                syntax::ConditionedType { .base = std::move(binding.type), .condition = std::move(call) });
            return functionFor(function, range, std::move(self), std::move(all));
        }

        void lift(syntax::Stmt& statement, Variables variables)
        {
            if (auto* const module = std::get_if<syntax::ModuleDecl>(&statement.node))
            {
                if (auto* const block = std::get_if<syntax::Block>(&module->body->node))
                    lift(block->statements, variables, Level::Top);
                return;
            }
            if (auto* const let = std::get_if<syntax::Let>(&statement.node))
                for (auto& binding: let->bindings)
                {
                    lift(binding);
                    if (let->kind != syntax::LetKind::Mutable || variables == Variables::OfThisFile
                        || isChecked(binding))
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
                lift(block->statements, Variables::OfThisFile, Level::Inside);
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

        /// @return Whether the condition of a variable is in a function, see functionOfVariable().
        [[nodiscard]] static bool isChecked(syntax::Binding const& binding)
        {
            auto const* const type =
                binding.type ? std::get_if<syntax::ConditionedType>(&binding.type->node) : nullptr;
            auto const* const call =
                type == nullptr ? nullptr : std::get_if<syntax::Call>(&type->condition->node);
            auto const* const callee =
                call == nullptr ? nullptr : std::get_if<syntax::Name>(&call->callee->node);
            return callee != nullptr && typedtree::isConditionName(callee->name);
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
            if (named != nullptr && named->condition == syntax::ValueCondition::Open)
            {
                if (_below.contains(std::string_view { named->name }.substr(named->name.rfind('.') + 1)))
                    return {};
                return takeOfValues(*type, *named);
            }
            if (auto* const tuple = std::get_if<syntax::TupleType>(&type->node))
                return takeOfTuple(*tuple, range);
            if (named == nullptr || _declared.contains(named->name))
                return {};
            if (named->name != ListName || named->arguments.size() != 1)
                return takeOfCases(*named, range);
            auto taken = takeConditions(named->arguments.front());
            for (auto& [place, condition]: taken)
            {
                condition = forEachElement(std::move(condition));
                place = range;
            }
            return taken;
        }

        /// Takes the conditions out of the elements of a tuple.
        [[nodiscard]] std::vector<Taken> takeOfTuple(syntax::TupleType& tuple, SourceRange range)
        {
            auto all = std::vector<Taken> {};
            for (auto const& [index, element]: std::views::enumerate(tuple.elements))
                for (auto& each: takeConditions(element))
                {
                    aboutField(*each.condition, std::to_string(index));
                    all.push_back({ .range = range, .condition = std::move(each.condition) });
                }
            return all;
        }

        /// Takes the conditions out of what an option or a result holds.
        [[nodiscard]] std::vector<Taken> takeOfCases(syntax::NamedType& named, SourceRange range)
        {
            auto all = std::vector<Taken> {};
            for (auto const& row: Cases)
            {
                if (row.type != named.name || row.argument >= named.arguments.size()
                    || _declared.contains(row.name))
                    continue;
                for (auto& each: takeConditions(named.arguments[row.argument]))
                    all.push_back(
                        { .range = range, .condition = ofCase(row.name, std::move(each.condition)) });
            }
            return all;
        }

        /// @param condition What holds for `self`, that which a case holds.
        /// @return `match self with | Some self -> condition | _ -> true`
        [[nodiscard]] syntax::ExprPtr ofCase(std::string_view name, syntax::ExprPtr condition)
        {
            auto const range = condition->range;
            auto held = make<syntax::Pattern>(nowhere(range), syntax::NamePattern { "self" });
            auto arms = std::vector<syntax::Arm> {};
            arms.push_back({ .range = range,
                             .pattern = make<syntax::Pattern>(
                                 nowhere(range),
                                 syntax::ConstructorPattern { .name = std::string { name },
                                                              .argument = std::move(held) }),
                             .guard = nullptr,
                             .body = std::move(condition) });
            arms.push_back({ .range = range,
                             .pattern = make<syntax::Pattern>(nowhere(range), syntax::WildcardPattern {}),
                             .guard = nullptr,
                             .body = make<syntax::Expr>(range, syntax::BoolLit { .value = true }) });
            return make<syntax::Expr>(
                range,
                syntax::Match { .subject = make<syntax::Expr>(nowhere(range), syntax::Name { "self" }),
                                .arms = std::move(arms) });
        }

        /// Takes the condition out of a type such as `Below<3>`, with the values in it.
        [[nodiscard]] std::vector<Taken> takeOfValues(syntax::TypeExpr const& type, syntax::NamedType& named)
        {
            auto const& kinds =
                _types.find(std::string_view { named.name }.substr(named.name.rfind('.') + 1))->second;
            auto values = std::vector<syntax::ExprPtr> {};
            for (auto const& [kind, argument]: std::views::zip(kinds, named.arguments))
                if (kind == ParameterKind::Value)
                    values.push_back(takeValue(*argument));
            named.condition = syntax::ValueCondition::Taken;
            auto taken = std::vector<Taken> {};
            taken.push_back({ .range = type.range,
                              .condition = make<syntax::Expr>(
                                  type.range,
                                  syntax::ValueFulfils { .value = make<syntax::Expr>(nowhere(type.range),
                                                                                     syntax::Name { "self" }),
                                                         .name = named.name,
                                                         .type = type.id,
                                                         .values = std::move(values) }) });
            return taken;
        }

        /// @return Whether a name can only be that of a type, so that it is a mistake as a value.
        [[nodiscard]] bool isOfType(std::string_view name) const
        {
            auto const last = name.substr(name.rfind('.') + 1);
            return syntax::isCapitalized(last) || _declared.contains(last) || primitiveNamed(last).has_value()
                   || last == ListName || last == OptionName || last == ResultName;
        }

        /// Takes the value out of an argument of a type.
        [[nodiscard]] syntax::ExprPtr takeValue(syntax::TypeExpr& argument)
        {
            if (auto* const value = std::get_if<syntax::ValueArgument>(&argument.node))
                return value->value != nullptr ? std::move(value->value)
                                               : make<syntax::Expr>(argument.range, syntax::ErrorExpr {});
            if (auto const* const parameter = std::get_if<syntax::TickType>(&argument.node))
                return make<syntax::Expr>(argument.range, syntax::ValueParameter { parameter->name });
            // The parser reads the `n` of `Vec<i64, n>` as the name of a type.
            if (auto const* const name = std::get_if<syntax::NamedType>(&argument.node);
                name != nullptr && name->arguments.empty() && !isOfType(name->name))
            {
                auto value = make<syntax::Expr>(argument.range, syntax::Name { name->name });
                argument.node = syntax::ValueArgument { nullptr };
                return value;
            }
            return make<syntax::Expr>(argument.range, syntax::ErrorExpr {});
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

        /// @return The functions for the conditions of a type and of its fields.
        [[nodiscard]] std::vector<syntax::StmtPtr> functionsOf(syntax::TypeDecl& type)
        {
            auto functions = std::vector<syntax::StmtPtr> {};
            if (hasValues(type))
                return functionsWithValues(type);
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

        /// @return The functions of a type that depends on values: one for its condition with those of its
        ///         fields, since only where the type is written is it known which values are meant, and one
        ///         for each value that the condition gives by an equation. None for a union with conditions
        ///         in its cases, which stay where they are.
        [[nodiscard]] std::vector<syntax::StmtPtr> functionsWithValues(syntax::TypeDecl& type)
        {
            auto functions = std::vector<syntax::StmtPtr> {};
            if (conditionsOf(type).empty())
                return functions;
            if (auto const* const choice = std::get_if<syntax::UnionDecl>(&type.definition))
                for (auto const& each: choice->cases)
                    if (std::ranges::any_of(each.parts, [](syntax::FieldDecl const& part) {
                            return hasCondition(*part.type);
                        }))
                        return functions;
            auto const range = type.condition ? type.condition->range : type.name.range;
            auto taken = std::vector<Taken> {};
            if (auto* const record = std::get_if<syntax::RecordDecl>(&type.definition))
                for (auto& field: record->fields)
                    for (auto& each: takeConditions(field.type))
                    {
                        aboutField(*each.condition, field.name);
                        taken.push_back(std::move(each));
                    }
            if (auto* const alias = std::get_if<syntax::AliasDecl>(&type.definition))
                taken = takeConditions(alias->type);
            auto own = type.condition
                           ? std::exchange(type.condition,
                                           make<syntax::Expr>(range, syntax::BoolLit { .value = true }))
                           : nullptr;
            type.lifting = syntax::Lifting::Done;
            _below.erase(type.name.name);
            for (auto const& [index, parameter]: std::views::enumerate(type.parameters))
                if (auto const* const equal =
                        parameter.type && own ? equationFor(parameter.name, *own) : nullptr)
                    if (auto value = asNumberOf(*parameter.type, copyOf(*equal)))
                        functions.push_back(functionFor(std::format("{}.'{}", type.name.name, index),
                                                        type.name.range,
                                                        selfOf(type, range),
                                                        std::move(value),
                                                        {},
                                                        copyOf(*parameter.type)));
            auto values = std::vector<syntax::Parameter> {};
            for (auto const& parameter: type.parameters)
                if (parameter.type)
                    values.push_back({ .range = range,
                                       .kind = syntax::ParameterKind::Single,
                                       .pattern = make<syntax::Pattern>(
                                           range, syntax::NamePattern { "'" + parameter.name }),
                                       .type = copyOf(*parameter.type) });
            functions.push_back(functionFor(type.name.name,
                                            type.name.range,
                                            selfOf(type, range),
                                            allOf(std::move(taken), std::move(own), range),
                                            std::move(values)));
            return functions;
        }

        /// @param value What a value parameter is equal to; can be null.
        /// @return It as a value of the parameter's type. A condition compares a `bigint` with any integer,
        /// but
        ///         what computes it needs a conversion.
        [[nodiscard]] syntax::ExprPtr asNumberOf(syntax::TypeExpr const& type, syntax::ExprPtr value)
        {
            auto const* const named = std::get_if<syntax::NamedType>(&type.node);
            if (value == nullptr || named == nullptr || named->name != "bigint")
                return value;
            auto const range = value->range;
            auto arguments = std::vector<syntax::ExprPtr> {};
            arguments.push_back(std::move(value));
            return make<syntax::Expr>(
                range,
                syntax::Call { .callee = make<syntax::Expr>(range, syntax::Name { named->name }),
                               .arguments = std::move(arguments) });
        }

        /// @return The type that a declaration makes, with its own parameters as arguments.
        [[nodiscard]] syntax::TypePtr selfOf(syntax::TypeDecl const& type, SourceRange range)
        {
            auto arguments = std::vector<syntax::TypePtr> {};
            for (auto const& parameter: type.parameters)
                arguments.push_back(
                    make<syntax::TypeExpr>(range, syntax::TickType { .name = parameter.name }));
            return make<syntax::TypeExpr>(
                range, syntax::NamedType { .name = type.name.name, .arguments = std::move(arguments) });
        }

        /// Moves the conditions in the types of parameters that are functions themselves into functions, see
        /// typedtree::conditionOfParameter(). Those that name another parameter of the definition, and those
        /// in the type of a result, stay where they are.
        [[nodiscard]] std::vector<syntax::StmtPtr> functionsOfParameters(syntax::Stmt& statement)
        {
            auto functions = std::vector<syntax::StmtPtr> {};
            auto* const let = std::get_if<syntax::Let>(&statement.node);
            if (let == nullptr)
                return functions;
            for (auto& binding: let->bindings)
            {
                auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
                if (name == nullptr || binding.purpose != syntax::BindingPurpose::Program)
                    continue;
                auto parameters = std::set<std::string> {};
                for (auto const& parameter: binding.parameters)
                    syntax::forEachName(*parameter.pattern, [&](syntax::Pattern const& each) {
                        parameters.insert(std::get<syntax::NamePattern>(each.node).name);
                    });
                for (auto const& [index, parameter]: std::views::enumerate(binding.parameters))
                {
                    auto* const type =
                        parameter.type && parameter.kind == syntax::ParameterKind::Single
                                && std::holds_alternative<syntax::NamePattern>(parameter.pattern->node)
                            ? std::get_if<syntax::FunctionType>(&parameter.type->node)
                            : nullptr;
                    if (type != nullptr && canBeFunction(*type, parameters))
                        functions.push_back(functionOfParameter(
                            typedtree::conditionOfParameter(name->name, static_cast<std::size_t>(index)),
                            parameter.type->range,
                            *type));
                }
            }
            return functions;
        }

        /// @param outer The names that such a function would not know.
        /// @return Whether the conditions in a function type can be moved into a function.
        [[nodiscard]] bool canBeFunction(syntax::FunctionType const& type, std::set<std::string> const& outer)
        {
            if (hasCondition(*type.result)
                || std::ranges::none_of(type.parameters, [](syntax::FunctionTypeParameter const& each) {
                       return hasCondition(*each.type);
                   }))
                return false;
            auto own = std::set<std::string> {};
            for (auto const& each: type.parameters)
                own.insert(each.name);
            return std::ranges::all_of(type.parameters, [&](syntax::FunctionTypeParameter const& each) {
                return each.passing == syntax::Passing::Look && copyOf(*each.type) != nullptr
                       && !hasValueParameter(*each.type) && !names(*each.type, outer, own);
            });
        }

        /// @return Whether something has one of these names, unless it is one of its own.
        template <typename Node>
        [[nodiscard]] static bool names(Node const& node,
                                        std::set<std::string> const& outer,
                                        std::set<std::string> const& own)
        {
            if constexpr (std::is_same_v<Node, syntax::Expr>)
                if (auto const* const name = std::get_if<syntax::Name>(&node.node))
                {
                    auto const first = name->name.substr(0, name->name.find('.'));
                    return outer.contains(first) && !own.contains(first);
                }
            if constexpr (std::is_same_v<Node, syntax::TypeExpr>)
                if (auto const* const name = std::get_if<syntax::NamedType>(&node.node);
                    name != nullptr && outer.contains(name->name) && !own.contains(name->name))
                    return true;
            auto found = false;
            syntax::forEachChild(node, [&](auto const& child) { found = found || names(child, outer, own); });
            return found;
        }

        [[nodiscard]] syntax::StmtPtr functionOfParameter(std::string const& name,
                                                          SourceRange range,
                                                          syntax::FunctionType& type)
        {
            auto taken = std::vector<Taken> {};
            auto parameters = std::vector<syntax::Parameter> {};
            for (auto const& [index, each]: std::views::enumerate(type.parameters))
            {
                auto const own = each.name.empty() ? std::format("'{}", index) : each.name;
                parameters.push_back({ .range = range,
                                       .kind = syntax::ParameterKind::Single,
                                       .pattern = make<syntax::Pattern>(range, syntax::NamePattern { own }),
                                       .type = copyOf(*each.type) });
                for (auto& condition: takeConditions(each.type))
                {
                    aboutOther(*condition.condition, [&] { return syntax::Name { own }; });
                    taken.push_back(std::move(condition));
                }
            }
            return functionFor(name, range, std::move(parameters), allOf(std::move(taken), nullptr, range));
        }

        /// Makes a condition about the value of a field one about the record: `self` becomes `self.field`.
        void aboutField(syntax::Expr& condition, std::string const& field)
        {
            aboutOther(condition, [&] {
                return syntax::Field { .base = make<syntax::Expr>(nowhere(condition.range),
                                                                  syntax::Name { "self" }),
                                       .name = field,
                                       .access = syntax::FieldAccess::Direct };
            });
        }

        /// Replaces `self` in a condition, but not where it is something else: an element, or what a case
        /// holds.
        /// @param other Makes what stands there instead.
        template <typename Other>
        void aboutOther(syntax::Expr& condition, Other const& other)
        {
            if (auto const* const name = std::get_if<syntax::Name>(&condition.node);
                name != nullptr && name->name == "self")
            {
                condition.node = other();
                if (!std::holds_alternative<syntax::Name>(condition.node))
                    condition.range = nowhere(condition.range);
                return;
            }
            // Inside of the condition of an element, `self` is that.
            if (auto const* const lambda = std::get_if<syntax::Lambda>(&condition.node);
                lambda != nullptr && lambda->purpose == syntax::LambdaPurpose::Element)
                return;
            if (auto* const match = std::get_if<syntax::Match>(&condition.node))
            {
                aboutOther(*match->subject, other);
                for (auto& arm: match->arms)
                    if (!namesSelf(*arm.pattern))
                    {
                        if (arm.guard)
                            aboutOther(*arm.guard, other);
                        aboutOther(*arm.body, other);
                    }
                return;
            }
            syntax::forEachChild(condition, [&]<typename Child>(Child& child) {
                if constexpr (std::is_same_v<Child, syntax::Expr>)
                    aboutOther(child, other);
            });
        }

        /// @return Whether a pattern gives something the name `self`, see ofCase().
        [[nodiscard]] static bool namesSelf(syntax::Pattern const& pattern)
        {
            auto found = false;
            syntax::forEachName(pattern, [&](syntax::Pattern const& each) {
                found = found || std::get<syntax::NamePattern>(each.node).name == "self";
            });
            return found;
        }

        /// @return What a condition says that a value parameter is equal to; null if it does not say it, or
        ///         only by another one.
        [[nodiscard]] static syntax::Expr const* equationFor(std::string_view parameter,
                                                             syntax::Expr const& condition)
        {
            if (auto const* const paren = std::get_if<syntax::Paren>(&condition.node))
                return equationFor(parameter, *paren->inner);
            auto const* const node = std::get_if<syntax::Binary>(&condition.node);
            if (node == nullptr)
                return nullptr;
            if (node->op == syntax::BinaryOp::And)
            {
                auto const* const left = equationFor(parameter, *node->left);
                return left != nullptr ? left : equationFor(parameter, *node->right);
            }
            auto const isIt = [&](syntax::Expr const& side) {
                auto const* const value = std::get_if<syntax::ValueParameter>(&side.node);
                return value != nullptr && value->name == parameter;
            };
            if (node->op != syntax::BinaryOp::Equal)
                return nullptr;
            if (isIt(*node->right) && !hasValueParameter(*node->left))
                return node->left.get();
            return isIt(*node->left) && !hasValueParameter(*node->right) ? node->right.get() : nullptr;
        }

        template <typename Node>
        [[nodiscard]] static bool hasValueParameter(Node const& node)
        {
            if constexpr (std::is_same_v<Node, syntax::Expr>)
                if (std::holds_alternative<syntax::ValueParameter>(node.node))
                    return true;
            auto found = false;
            syntax::forEachChild(node, [&](auto const& child) { found = found || hasValueParameter(child); });
            return found;
        }

        /// @return The same expression once more; null if it is made of more than names, fields, numbers,
        ///         calls and operators.
        [[nodiscard]] syntax::ExprPtr copyOf(syntax::Expr const& expr)
        {
            if (auto const* const name = std::get_if<syntax::Name>(&expr.node))
                return make<syntax::Expr>(expr.range, *name);
            if (auto const* const number = std::get_if<syntax::NumberLit>(&expr.node))
                return make<syntax::Expr>(expr.range, *number);
            if (auto const* const paren = std::get_if<syntax::Paren>(&expr.node))
                return copyOf(*paren->inner);
            if (auto const* const field = std::get_if<syntax::Field>(&expr.node))
            {
                auto base = copyOf(*field->base);
                return base == nullptr ? nullptr
                                       : make<syntax::Expr>(expr.range,
                                                            syntax::Field { .base = std::move(base),
                                                                            .name = field->name,
                                                                            .access = field->access });
            }
            if (auto const* const node = std::get_if<syntax::Binary>(&expr.node))
            {
                auto left = copyOf(*node->left);
                auto right = copyOf(*node->right);
                return left == nullptr || right == nullptr
                           ? nullptr
                           : binary(node->op, std::move(left), std::move(right), expr.range);
            }
            auto const* const call = std::get_if<syntax::Call>(&expr.node);
            if (call == nullptr)
                return nullptr;
            auto callee = copyOf(*call->callee);
            auto arguments = std::vector<syntax::ExprPtr> {};
            for (auto const& argument: call->arguments)
                arguments.push_back(copyOf(*argument));
            auto const isMissing = [](syntax::ExprPtr const& argument) {
                return argument == nullptr;
            };
            if (callee == nullptr || std::ranges::any_of(arguments, isMissing))
                return nullptr;
            return make<syntax::Expr>(
                expr.range, syntax::Call { .callee = std::move(callee), .arguments = std::move(arguments) });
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
            if (std::holds_alternative<syntax::ValueArgument>(type.node))
                return make<syntax::TypeExpr>(type.range, syntax::ValueArgument { nullptr });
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
                type.range,
                syntax::NamedType { .name = named->name,
                                    .arguments = std::move(arguments),
                                    // Whoever makes the copy looks at the condition elsewhere.
                                    .condition = named->condition == syntax::ValueCondition::None
                                                     ? syntax::ValueCondition::None
                                                     : syntax::ValueCondition::Taken });
        }

        /// @param type What the condition belongs to, see typedtree::conditionName().
        /// @param place Where that is named.
        /// @param self The type of `self`.
        /// @param condition The condition; or another value.
        /// @param values More parameters.
        /// @param result The type of the value; null for a condition.
        [[nodiscard]] syntax::StmtPtr functionFor(std::string const& type,
                                                  SourceRange place,
                                                  syntax::TypePtr self,
                                                  syntax::ExprPtr condition,
                                                  std::vector<syntax::Parameter> values = {},
                                                  syntax::TypePtr result = nullptr)
        {
            auto const range = condition->range;
            auto parameters = std::vector<syntax::Parameter> {};
            parameters.push_back({ .range = range,
                                   .kind = syntax::ParameterKind::Single,
                                   .pattern = make<syntax::Pattern>(range, syntax::NamePattern { "self" }),
                                   .type = std::move(self) });
            std::ranges::move(values, std::back_inserter(parameters));
            return functionFor(type, place, std::move(parameters), std::move(condition), std::move(result));
        }

        [[nodiscard]] syntax::StmtPtr functionFor(std::string const& type,
                                                  SourceRange place,
                                                  std::vector<syntax::Parameter> parameters,
                                                  syntax::ExprPtr condition,
                                                  syntax::TypePtr result = nullptr)
        {
            auto const range = condition->range;
            auto const purpose =
                result == nullptr ? syntax::BindingPurpose::Condition : syntax::BindingPurpose::Value;
            if (result == nullptr)
                result = make<syntax::TypeExpr>(range, syntax::NamedType { .name = "bool", .arguments = {} });
            auto bindings = std::vector<syntax::Binding> {};
            bindings.push_back({ .range = range,
                                 .target = make<syntax::Pattern>(
                                     place, syntax::NamePattern { typedtree::conditionName(type) }),
                                 .parameters = std::move(parameters),
                                 .type = std::move(result),
                                 .clauses = {},
                                 .body = std::move(condition),
                                 .head = range,
                                 .equals = range,
                                 .purpose = purpose });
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
        DeclaredNames const& _declared;
        ValueTypes const& _types;
        DeclaredNames _below; ///< The types of the file that depend on values and have no function yet.
    };
} // namespace

void liftConditions(syntax::File& file,
                    typedtree::FileKind kind,
                    ValueTypes imported,
                    FindParameters const& earlier)
{
    auto own = ValueTypes {};
    addValueTypes(file.statements, own);
    auto below = std::views::keys(own) | std::ranges::to<DeclaredNames>();
    for (auto& [name, kinds]: own)
        imported.insert_or_assign(name, std::move(kinds));
    if (earlier || !imported.empty())
        for (auto& statement: file.statements)
            openValueTypes(*statement, imported, earlier);
    auto declared = DeclaredNames {};
    addDeclared(file.statements, declared);
    auto const variables =
        kind == typedtree::FileKind::Session ? Variables::OfOthersToo : Variables::OfThisFile;
    Lifter { file.nodeCount, declared, imported, std::move(below) }.lift(
        file.statements, variables, Level::Top);
}

} // namespace endo::frontend
