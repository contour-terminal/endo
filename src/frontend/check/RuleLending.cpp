// SPDX-License-Identifier: Apache-2.0
#include <format>
#include <optional>
#include <string_view>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>

/// @file RuleLending.cpp
/// The words for owners and lending are read, but nothing checks yet what they promise. So a program with one
/// of them is refused.
namespace endo::frontend
{

namespace
{
    /// Finds the words.
    class LendingWalk: public RuleWalk
    {
      public:
        /// @param reports Receives the errors; must outlive this object.
        explicit LendingWalk(Reports& reports): _reports { reports } {}

        void found(syntax::Expr const& /*whole*/, syntax::Paren const& node)
        {
            if (node.lending)
                refuse(*node.lending, "mut");
        }

        void found(syntax::Expr const& /*whole*/, syntax::Lambda const& node) { lookAt(node.parameters); }

        void found(syntax::Stmt const& /*whole*/, syntax::Let const& node)
        {
            for (auto const& binding: node.bindings)
                lookAt(binding.parameters);
        }

        void found(syntax::TypeExpr const& /*whole*/, syntax::FunctionType const& node)
        {
            lookAt(node.parameters);
        }

        void found(syntax::Stmt const& /*whole*/, syntax::PropertyDecl const& node)
        {
            for (auto const& accessor: node.accessors)
                lookAt(accessor.function.parameters);
        }

        void found(syntax::Stmt const& /*whole*/, syntax::TypeDecl const& node)
        {
            if (node.owned)
                refuse(*node.owned, "own type");
            else if (node.closing)
                refuse(node.closing->range, "closed by");
            if (auto const* const record = std::get_if<syntax::RecordDecl>(&node.definition))
                for (auto const& field: record->fields)
                    if (field.changing)
                        refuse(*field.changing, "mut");
        }

      private:
        /// @param parameters Those of a function or of a function type.
        void lookAt(auto const& parameters)
        {
            for (auto const& each: parameters)
                if (each.passing != syntax::Passing::Look)
                    refuse(each.range, each.passing == syntax::Passing::Take ? "own" : "mut");
        }

        void refuse(SourceRange const& range, std::string_view word)
        {
            _reports.error(
                range,
                std::format("'{}' is not available here yet", word),
                "leave it out; values that need it, such as connections, are closed with 'let use'");
        }

        Reports& _reports;
    };
} // namespace

void checkLending(RuleInput const& input, Reports& reports)
{
    auto walk = LendingWalk { reports };
    walk.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
