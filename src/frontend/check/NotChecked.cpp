// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

#include <frontend/check/NotChecked.hpp>
#include <frontend/check/RuleWalk.hpp>

namespace endo::frontend
{

namespace
{
    /// A clause and its word.
    struct ClauseWord
    {
        syntax::ClauseKind kind {};
        std::string_view word;
    };

    constexpr auto ClauseWords = std::array {
        ClauseWord { .kind = syntax::ClauseKind::Requires, .word = "requires" },
        ClauseWord { .kind = syntax::ClauseKind::Ensures, .word = "ensures" },
        ClauseWord { .kind = syntax::ClauseKind::Invariant, .word = "invariant" },
        ClauseWord { .kind = syntax::ClauseKind::Decreases, .word = "decreases" },
    };

    /// @return The word that such a clause starts with.
    [[nodiscard]] std::string_view wordOf(syntax::ClauseKind kind)
    {
        auto const rows = std::span { ClauseWords };
        auto const row = std::ranges::find(rows, kind, &ClauseWord::kind);
        return row == rows.end() ? std::string_view { "clause" } : row->word;
    }

    /// Whether a type is one of several.
    template <typename Type, typename... Types>
    concept OneOf = (std::is_same_v<Type, Types> || ...);

    /// A statement that has a place at the top level of a module, is listed for itself, or is an error.
    template <typename Node>
    concept FitsInModule = OneOf<Node,
                                 syntax::Let,
                                 syntax::PropertyDecl,
                                 syntax::TypeDecl,
                                 syntax::ModuleDecl,
                                 syntax::ImportStmt,
                                 syntax::OpenStmt,
                                 syntax::Assert,
                                 syntax::Assume,
                                 syntax::ErrorStmt>;

    /// Collects what nothing checks.
    class NotCheckedWalk: public RuleWalk
    {
      public:
        void found(syntax::Stmt const& /*whole*/, syntax::Let const& node)
        {
            for (auto const& binding: node.bindings)
                add(binding.clauses);
        }

        void found(syntax::Stmt const& /*whole*/, syntax::PropertyDecl const& node)
        {
            for (auto const& accessor: node.accessors)
                add(accessor.function.clauses);
        }

        void found(syntax::Stmt const& /*whole*/, syntax::While const& node) { add(node.clauses); }

        void found(syntax::Stmt const& /*whole*/, syntax::For const& node) { add(node.clauses); }

        void found(syntax::Stmt const& whole, syntax::Assert const& /*node*/) { add(whole.range, "assert"); }

        void found(syntax::Stmt const& whole, syntax::Assume const& /*node*/) { add(whole.range, "assume"); }

        void found(syntax::Stmt const& /*whole*/, syntax::TypeDecl const& node)
        {
            if (node.condition)
                add(node.condition->range, "where");
        }

        void found(syntax::TypeExpr const& /*whole*/, syntax::ConditionedType const& node)
        {
            if (node.condition)
                add(node.condition->range, "where");
        }

        void found(syntax::TypeExpr const& /*whole*/, syntax::FunctionType const& node) { add(node.uses); }

        void found(syntax::Expr const& whole, syntax::CommandExpr const& /*node*/)
        {
            add(whole.range, "command");
        }

        void add(std::optional<syntax::EffectList> const& effects)
        {
            if (effects)
                add(effects->range, "uses");
        }

        void add(SourceRange range, std::string_view what)
        {
            _entries.push_back({ .range = range, .what = std::string { what } });
        }

        /// @return What was found, in the order of the places. Can be called once.
        [[nodiscard]] std::vector<NotChecked> take()
        {
            std::ranges::stable_sort(_entries, {}, &NotChecked::range);
            return std::move(_entries);
        }

      private:
        void add(syntax::Clauses const& clauses)
        {
            add(clauses.uses);
            for (auto const& clause: clauses.conditions)
                add(clause.range, wordOf(clause.kind));
        }

        std::vector<NotChecked> _entries;
    };

    /// Collects each `let manual`.
    class ManualWalk: public RuleWalk
    {
      public:
        /// @param places Receives the places; must outlive this object.
        explicit ManualWalk(std::vector<SourceRange>& places): _places { places } {}

        void found(syntax::Stmt const& whole, syntax::Let const& node)
        {
            if (node.kind == syntax::LetKind::Manual)
                _places.push_back(whole.range);
        }

      private:
        std::vector<SourceRange>& _places;
    };
} // namespace

std::vector<NotChecked> findNotChecked(syntax::File const& file, typedtree::FileKind kind)
{
    auto walk = NotCheckedWalk {};
    walk.add(file.uses);
    if (kind == typedtree::FileKind::Module)
        for (auto const& statement: file.statements)
            std::visit(
                [&]<typename Node>(Node const& /*node*/) {
                    if constexpr (!FitsInModule<Node>)
                        walk.add(statement->range, "module top level");
                },
                statement->node);
    walk.visitAll(file);
    return walk.take();
}

std::vector<SourceRange> findManualResources(syntax::File const& file)
{
    auto places = std::vector<SourceRange> {};
    auto walk = ManualWalk { places };
    walk.visitAll(file);
    return places;
}

} // namespace endo::frontend
