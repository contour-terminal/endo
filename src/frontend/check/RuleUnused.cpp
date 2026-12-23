// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <variant>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/syntax/Parser.hpp>

namespace endo::frontend
{

namespace
{
    /// Finds the statements that are an expression whose value is lost.
    class UnusedValues: public RuleWalk
    {
      public:
        UnusedValues(TypedFile const& file, Reports& reports): _file { file }, _reports { reports } {}

        /// A module holds no lines of this kind; those in it have been reported.
        void found(syntax::Stmt const& /*statement*/, syntax::ModuleDecl const& module)
        {
            _moduleBody = module.body->id;
        }

        /// The last line of a block is its value.
        void found(syntax::Expr const& expr, syntax::Block const& block)
        {
            auto const statements = std::span { block.statements };
            if (!statements.empty() && expr.id != _moduleBody)
                checkAll(statements.first(statements.size() - 1));
        }

        void checkAll(std::span<syntax::StmtPtr const> statements)
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, statements.size()))
            {
                // The rest of the line could not be read, and may use the value.
                auto const isCutOff =
                    index + 1 < statements.size()
                    && std::holds_alternative<syntax::ErrorStmt>(statements[index + 1]->node);
                if (!isCutOff)
                    check(*statements[index]);
            }
        }

      private:
        void check(syntax::Stmt const& statement)
        {
            auto const* const line = std::get_if<syntax::ExprStmt>(&statement.node);
            auto const* const type = line == nullptr ? nullptr : typeOfNode(_file, line->expr->id);
            if (type == nullptr || isUnit(*type) || hasError(*line->expr))
                return;
            if (std::holds_alternative<typedtree::ResultType>(*type))
            {
                _reports.error(line->expr->range,
                               "this result is not used",
                               "handle its 'Error' with 'match' or '?', or write 'ignore' in front of it");
                return;
            }
            // A function that takes `()` and is not called has been reported.
            auto const* const function = std::get_if<typedtree::FunctionType>(type);
            if (function == nullptr || !isUnit(_file.types[function->parameter]))
                _reports.error(line->expr->range,
                               "this value is not used",
                               "keep it with 'let', or write 'ignore' in front of it");
        }

        /// @return Whether a part of a node could not be read. What its value would be is not known then.
        template <typename Node>
        [[nodiscard]] static bool hasError(Node const& node)
        {
            auto result = std::holds_alternative<syntax::ErrorNode<Node>>(node.node);
            syntax::forEachChild(node, [&](auto const& child) { result = result || hasError(child); });
            return result;
        }

        [[nodiscard]] static bool isUnit(typedtree::Type const& type)
        {
            auto const* const primitive = std::get_if<typedtree::PrimitiveType>(&type);
            return primitive != nullptr && primitive->primitive == typedtree::Primitive::Unit;
        }

        TypedFile const& _file;
        Reports& _reports;
        std::optional<syntax::NodeId> _moduleBody; ///< The block of the last module that was found.
    };

    /// Checks the value of a part of a typed line.
    void checkBareValue(TypedFile const& file, SessionPart const& part, Reports& reports)
    {
        for (auto const& statement: file.resolved.file.statements)
        {
            auto const* const line = std::get_if<syntax::ExprStmt>(&statement->node);
            auto const known = line == nullptr ? file.typeOf.end() : file.typeOf.find(line->expr->id);
            if (known == file.typeOf.end())
                continue;
            auto const type = [&] {
                return toString(Scheme { .types = file.types, .type = known->second, .variables = {} });
            };
            auto const form = bareFormOf(file.types[known->second]);
            if (form == BareForm::Function)
            {
                auto const* const name = std::get_if<syntax::Name>(&line->expr->node);
                auto const what =
                    name == nullptr ? std::string { "this function" } : std::format("'{}'", name->name);
                reports.error(line->expr->range, std::format("{} needs an argument: {}", what, type()));
            }
            else if (form == BareForm::Other && part.deciding == syntax::Deciding::Yes)
            {
                reports.error(
                    line->expr->range,
                    std::format("a value of type {} cannot decide whether the next command runs", type()),
                    "write a condition, or ';' to run both");
            }
        }
    }
} // namespace

void checkUnusedValues(RuleInput const& input, Reports& reports)
{
    auto const& file = input.file.resolved.file;
    auto rule = UnusedValues { input.file, reports };
    if (input.part != nullptr && input.part->role != syntax::PartRole::Statement)
        checkBareValue(input.file, *input.part, reports);
    else if (input.file.resolved.kind != typedtree::FileKind::Module)
        rule.checkAll(file.statements);
    rule.visitAll(file);
}

} // namespace endo::frontend
