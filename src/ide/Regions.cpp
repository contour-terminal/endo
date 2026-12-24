// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <map>
#include <ranges>
#include <type_traits>
#include <variant>

#include <ide/Regions.hpp>
#include <ide/TreeWalk.hpp>

namespace endo::ide
{

using namespace frontend;

namespace
{
    template <typename Part, typename... Parts>
    inline constexpr auto IsOneOf = (std::is_same_v<Part, Parts> || ...);

    /// The nodes that can be folded.
    template <typename Part>
    inline constexpr auto IsFoldable = IsOneOf<Part,
                                               syntax::Let,
                                               syntax::PropertyDecl,
                                               syntax::TypeDecl,
                                               syntax::ModuleDecl,
                                               syntax::While,
                                               syntax::For,
                                               syntax::Lambda,
                                               syntax::If,
                                               syntax::Match,
                                               syntax::TryWith,
                                               syntax::TryFinally,
                                               syntax::Seq,
                                               syntax::Record,
                                               syntax::Update,
                                               syntax::List,
                                               syntax::Comprehension>;

    /// Collects what can be folded.
    class FoldFinder
    {
      public:
        void add(uint32_t firstLine, uint32_t lastLine, FoldKind kind)
        {
            if (firstLine >= lastLine)
                return;
            auto const fold = Fold { .firstLine = firstLine, .lastLine = lastLine, .kind = kind };
            auto const [found, isNew] = _folds.try_emplace(firstLine, fold);
            if (!isNew && found->second.lastLine < lastLine)
                found->second = fold;
        }

        /// Adds runs of parts that stand on lines below each other.
        template <typename Parts>
        void addRuns(Parts const& ranges, FoldKind kind)
        {
            for (auto const &run:
                 ranges | std::views::chunk_by([](SourceRange const& left, auto const& right) {
                     return left.endLine + 1 == right.line;
                 }))
            {
                auto const first = *std::ranges::begin(run);
                auto last = first.endLine;
                for (auto const& range: run)
                    last = range.endLine;
                add(first.line, last, kind);
            }
        }

        [[nodiscard]] std::vector<Fold> take() const
        {
            return _folds | std::views::values | std::ranges::to<std::vector>();
        }

      private:
        std::map<uint32_t, Fold> _folds; ///< By the first lines.
    };

    [[nodiscard]] bool isImport(syntax::StmtPtr const& statement)
    {
        return std::holds_alternative<syntax::ImportStmt>(statement->node)
               || std::holds_alternative<syntax::OpenStmt>(statement->node);
    }
} // namespace

std::vector<Fold> foldsOf(Analysis const& analysis)
{
    auto finder = FoldFinder {};
    forEachNode(analysis.tree(), [&](auto const& node) {
        std::visit(
            [&]<typename Part>(Part const& /*part*/) {
                if constexpr (IsFoldable<Part>)
                    finder.add(node.range.line, node.range.endLine, FoldKind::Code);
            },
            node.node);
    });
    auto const comments = analysis.tree().comments | std::views::filter([](syntax::Comment const& comment) {
                              return comment.place == syntax::CommentPlace::OwnLine;
                          })
                          | std::views::transform(&syntax::Comment::range) | std::ranges::to<std::vector>();
    finder.addRuns(comments, FoldKind::Comment);
    auto const imports = analysis.tree().statements | std::views::filter(isImport)
                         | std::views::transform([](auto const& statement) { return statement->range; })
                         | std::ranges::to<std::vector>();
    finder.addRuns(imports, FoldKind::Imports);
    return finder.take();
}

std::vector<SourceRange> selectionsAt(Analysis const& analysis, SourcePosition position)
{
    auto const& lines = analysis.lines();
    auto const end = lines.positionAt(lines.source().size());
    auto ranges =
        std::vector<SourceRange> { { .line = 1, .column = 1, .endLine = end.line, .endColumn = end.column } };
    auto const add = [&](SourceRange const& range) {
        auto const& around = ranges.back();
        if (range != around && startOf(around) <= startOf(range) && endOf(range) <= endOf(around)
            && startOf(range) <= position && position <= endOf(range))
            ranges.push_back(range);
    };
    for (auto const& node: analysis.nodesAt(position))
        std::visit([&](auto const* each) { add(each->range); }, node);
    if (auto const* const name = analysis.nameAt(position))
        add(name->range);
    std::ranges::reverse(ranges);
    return ranges;
}

} // namespace endo::ide
