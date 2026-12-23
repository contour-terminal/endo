// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <iterator>
#include <ranges>
#include <tuple>
#include <unordered_set>
#include <utility>

#include "ValidatorParts.hpp"

namespace endo::typedtree::validation
{

namespace
{
    /// @return How many children a node must have, where its names say so more exactly than its kind.
    template <typename Kind>
    ChildCount expectedChildren(Kind const& kind)
    {
        auto const exactly = [](std::size_t count) {
            auto const number = static_cast<uint32_t>(count);
            return ChildCount { .least = number, .most = number };
        };
        return std::visit(
            [&]<typename Node>(Node const& node) {
                if constexpr (requires { node.names; })
                    return exactly(std::max<std::size_t>(node.names.size(), Node::Info.children.least));
                else if constexpr (requires { node.fields; })
                    return exactly(Node::Info.children.least + node.fields.size());
                else
                    return Node::Info.children;
            },
            kind);
    }

    /// @return A message if the number of children is wrong.
    std::optional<std::string> checkCount(std::string_view name, std::size_t count, ChildCount expected)
    {
        if (count >= expected.least && count <= expected.most)
            return std::nullopt;
        return std::format("{} has {}, expected {}{}",
                           name,
                           counted(count, "child", "children"),
                           expected.least == expected.most ? "" : "at least ",
                           expected.least);
    }

    bool isValidRange(SourceRange const& range)
    {
        return range.line >= 1 && range.column >= 1 && range.endColumn >= 1
               && std::tie(range.endLine, range.endColumn) >= std::tie(range.line, range.column);
    }

    class StructureChecker
    {
      public:
        explicit StructureChecker(Tree const& tree): _tree { tree } {}

        std::vector<ValidationError> check()
        {
            checkTypeTable();
            checkDeclaredTypes();
            for (auto const& binding: _tree.bindings())
                if (auto const* function = std::get_if<Function>(&binding.definition))
                    enter(function->body);
            for (auto const statement: _tree.main().statements)
                enter(statement);
            while (!_pending.empty())
            {
                auto const id = _pending.back();
                _pending.pop_back();
                checkExpr(id);
            }
            return std::move(_errors);
        }

      private:
        void report(std::string message)
        {
            _errors.push_back({ .message = std::move(message), .where = _where });
        }

        /// Checks a type that something mentions.
        void checkType(TypeId id)
        {
            if (!_tree.types().contains(id))
                report(std::format("unknown type {}", std::to_underlying(id)));
        }

        void checkTypeTable()
        {
            auto const& types = _tree.types();
            for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(types.size())))
            {
                auto const& type = types[TypeId { index }];
                for (auto const part: partsOf(type))
                    if (std::to_underlying(part) >= index)
                        report(std::format("type {} refers to type {}, which does not come before it",
                                           index,
                                           std::to_underlying(part)));
                if (auto const* tuple = std::get_if<TupleType>(&type); tuple && tuple->elements.size() < 2)
                    report(std::format("type {} is a tuple with less than two elements", index));
            }
        }

        void checkFields(std::span<Field const> fields)
        {
            for (auto const& field: fields)
                checkType(field.type);
        }

        void checkDeclaredTypes()
        {
            for (auto const decls: { _tree.typeDecls(), _tree.usedTypes() })
                for (auto const& decl: decls)
                {
                    if (auto const* record = std::get_if<RecordDecl>(&decl.definition))
                        checkFields(record->fields);
                    else if (auto const* alternatives = std::get_if<UnionDecl>(&decl.definition))
                        for (auto const& alternative: alternatives->cases)
                            checkFields(alternative.fields);
                }
            for (auto const& used: _tree.usedFunctions())
                checkType(used.type);
            for (auto const& binding: _tree.bindings())
            {
                checkType(binding.type);
                if (auto const* function = std::get_if<Function>(&binding.definition))
                    for (auto const& param: function->params)
                        checkType(param.type);
            }
        }

        /// Visits an expression that something refers to.
        void enter(ExprId id)
        {
            if (!_tree.contains(id))
                report(std::format("unknown expression {}", std::to_underlying(id)));
            else if (!_seenExprs.insert(id).second)
                report(std::format("expression {} has more than one parent", std::to_underlying(id)));
            else
                _pending.push_back(id);
        }

        void checkExpr(ExprId id)
        {
            _where = id;
            auto const& expr = _tree.expr(id);
            auto const name = nodeInfo(expr.kind).name;
            if (!isValidRange(expr.range))
                report(std::format("{} has an invalid range", name));
            if (auto message = checkCount(name, expr.children.size(), expectedChildren(expr.kind)))
                report(*std::move(message));
            std::ranges::for_each(typesMentionedBy(expr), [&](TypeId type) { checkType(type); });
            std::ranges::for_each(expr.marks, [&](MarkId mark) { checkMark(mark, expr); });
            std::ranges::for_each(expr.children, [&](ExprId child) { enter(child); });

            if (auto const* command = std::get_if<CommandExpr>(&expr.kind))
                checkCommand(*command);

            auto const hasArms = std::holds_alternative<MatchExpr>(expr.kind)
                                 || std::holds_alternative<TryWithExpr>(expr.kind);
            if (hasArms && armsOf(expr).empty())
                report(std::format("{} has no arms", name));
            for (auto const& arm: armsOf(expr))
            {
                checkPatterns(arm.pattern);
                if (arm.guard)
                    enter(*arm.guard);
                enter(arm.body);
            }
        }

        void checkCommand(CommandExpr const& command)
        {
            if (command.stages.empty())
                report("command has no stages");
            std::ranges::for_each(operandsOf(command), [&](ExprId operand) { enter(operand); });

            auto const checkRange = [&](std::string_view name, SourceRange const& range) {
                if (!isValidRange(range))
                    report(std::format("{} has an invalid range", name));
            };
            for (auto const& variable: command.variables)
                checkRange("set", variable.range);
            if (command.input)
                checkRange("input", command.input->range);
            for (auto const& stage: command.stages)
            {
                checkRange("a stage of command", stage.range);
                for (auto const& argument: stage.arguments)
                    if (argument.pattern)
                        checkRange("pattern", argument.pattern->range);
                for (auto const& redirect: stage.redirects)
                    checkRange("redirect", redirect.range);
            }
        }

        void checkMark(MarkId id, Expr const& expr)
        {
            auto const number = std::to_underlying(id);
            if (!_tree.contains(id))
                report(std::format("unknown mark {}", number));
            else if (!_seenMarks.insert(id).second)
                report(std::format("mark {} is used twice", number));
            else if (_tree.mark(id).range != expr.range)
                report(std::format("mark {} has another range than its expression", number));
        }

        void checkPatterns(PatternId root)
        {
            auto pending = std::vector { root };
            while (!pending.empty())
            {
                auto const id = pending.back();
                pending.pop_back();
                if (!_tree.contains(id))
                {
                    report(std::format("unknown pattern {}", std::to_underlying(id)));
                    continue;
                }
                if (!_seenPatterns.insert(id).second)
                {
                    report(std::format("pattern {} has more than one parent", std::to_underlying(id)));
                    continue;
                }
                auto const& pattern = _tree.pattern(id);
                auto const name = std::format("pattern {}", nodeInfo(pattern.kind).name);
                if (!isValidRange(pattern.range))
                    report(std::format("{} has an invalid range", name));
                if (auto message = checkCount(name, pattern.children.size(), expectedChildren(pattern.kind)))
                    report(*std::move(message));
                checkType(pattern.type);
                std::ranges::copy(pattern.children, std::back_inserter(pending));
            }
        }

        Tree const& _tree;
        std::vector<ValidationError> _errors;
        std::optional<ExprId> _where; ///< The expression being checked.
        std::vector<ExprId> _pending; ///< Expressions still to be checked.
        std::unordered_set<ExprId> _seenExprs;
        std::unordered_set<PatternId> _seenPatterns;
        std::unordered_set<MarkId> _seenMarks;
    };
} // namespace

std::vector<TypeId> typesMentionedBy(Expr const& expr)
{
    auto types = std::vector { expr.type };
    std::visit(
        [&]<typename Node>(Node const& node) {
            if constexpr (requires { node.typeArguments; })
                types.insert(types.end(), node.typeArguments.begin(), node.typeArguments.end());
            else if constexpr (requires { node.params; })
                std::ranges::transform(node.params, std::back_inserter(types), &Param::type);
            else if constexpr (requires { node.catches; })
                types.push_back(node.catches);
        },
        expr.kind);
    return types;
}

std::vector<ValidationError> checkStructure(Tree const& tree)
{
    return StructureChecker { tree }.check();
}

} // namespace endo::typedtree::validation
