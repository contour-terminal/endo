// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <format/LineWriter.hpp>
#include <frontend/SourcePosition.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::format
{

/// Lays out a syntax tree of the strict language.
///
/// Each node is first tried on the current line, see attempt(). If it does not fit there, its overload of
/// layout() writes it on several lines; while a trial is going on, the same overload writes it on one.
///
/// Parentheses are nodes of the tree, so none are added or removed.
class Layouter
{
  public:
    /// @param source The source of the file; must outlive the layouter.
    /// @param file Its tree, without errors; must outlive the layouter.
    /// @param config How to format; must outlive the layouter.
    /// @param kept The indices of the statements of the top level to copy from the source; must outlive the
    ///             layouter.
    Layouter(frontend::SourceLines const& source,
             frontend::syntax::File const& file,
             FormatConfig const& config,
             std::set<std::size_t> const& kept):
        _source { source },
        _file { file },
        _kept { kept },
        _lineWidth { config.maxLineWidth },
        _out { source, file.comments, config }
    {
        _dense.reserve(source.source().size() + 1);
        _dense.push_back(0);
        for (auto const byte: source.source())
            _dense.push_back(_dense.back() + (std::string_view { " \t\r\n" }.contains(byte) ? 0U : 1U));
    }

    /// @return The formatted file.
    [[nodiscard]] std::string run();

  private:
    using Expr = frontend::syntax::Expr;
    using Stmt = frontend::syntax::Stmt;
    using Pattern = frontend::syntax::Pattern;
    using TypeExpr = frontend::syntax::TypeExpr;
    using SourceRange = frontend::SourceRange;

    // {{{ The source
    [[nodiscard]] std::size_t startOffset(SourceRange const& range) const;
    [[nodiscard]] std::size_t endOffset(SourceRange const& range) const;
    [[nodiscard]] std::string_view slice(SourceRange const& range) const;
    [[nodiscard]] bool startsWith(SourceRange const& range, std::string_view text) const;

    void comments(SourceRange const& range) { _out.commentsBefore(startOffset(range)); }

    void verbatim(SourceRange const& range);
    /// Writes the comments in front of a word of the source that the tree has no node for.
    /// @param word The word, such as `else`.
    /// @param from Where to look for it.
    void commentsBeforeWord(std::string_view word, std::size_t from);
    /// @return Where a word of the source stands, behind a place and outside of comments.
    [[nodiscard]] std::size_t wordOffset(std::string_view word, std::size_t from) const;
    /// @return Whether a node can be short enough for a line: it has no more characters besides white space.
    [[nodiscard]] bool mayFit(SourceRange const& range) const;
    /// @return Whether a node can be tried on one line: it is short enough and has no comment in it.
    [[nodiscard]] bool mayBeFlat(SourceRange const& range) const;
    /// @return The place behind the separator that follows a place, or the place itself.
    [[nodiscard]] std::size_t sourceBehind(std::size_t offset) const;

    // }}}

    /// Writes something on the current line, if that works.
    /// @param render Writes it.
    /// @param unlimited Whether the line may become too wide.
    /// @return Whether it was written.
    template <typename Render>
    [[nodiscard]] bool attempt(Render&& render, bool unlimited = false)
    {
        auto trial = _out.begin();
        std::forward<Render>(render)();
        return _out.commit(std::move(trial), unlimited);
    }

    /// Fails the trial that is going on. @return Whether there is one.
    bool refuseFlat() noexcept
    {
        if (!_out.isTrying())
            return false;
        _out.fail();
        return true;
    }

    // {{{ Statements (LayoutStmt.cpp)
    void statements(std::span<frontend::syntax::StmtPtr const> list, bool isTopLevel);

    /// Lines between `# endo format off` and `# endo format on`.
    struct Region
    {
        std::size_t off; ///< The line of the comment that switches formatting off.
        std::size_t on;  ///< That of the one that switches it on again, or the last line of the file.
    };

    void findRegions();
    void findStringLines(Stmt const& statement);
    [[nodiscard]] Region const* regionAt(std::size_t line) const;
    /// Copies the lines of a region from the source, indented as the current place is.
    /// @param region Which one.
    /// @param line The first line of code in it that is to be copied.
    /// @param last The line to stop at.
    void copyRegion(Region const& region, std::size_t line, std::size_t last);
    void statement(Stmt const& statement);

    void layout(frontend::syntax::ExprStmt const& node) { expression(*node.expr); }

    void layout(frontend::syntax::Let const& let);
    void layout(frontend::syntax::PropertyDecl const& property);
    void layout(frontend::syntax::TypeDecl const& declaration);
    void layout(frontend::syntax::ModuleDecl const& declaration);
    void layout(frontend::syntax::ImportStmt const& node);
    void layout(frontend::syntax::OpenStmt const& node);
    void layout(frontend::syntax::While const& loop);
    void layout(frontend::syntax::For const& loop);
    void layout(frontend::syntax::Break const& node);
    void layout(frontend::syntax::Continue const& node);
    void layout(frontend::syntax::Yield const& node);
    void layout(frontend::syntax::Assert const& node);
    void layout(frontend::syntax::Assume const& node);

    void layout(frontend::syntax::ErrorStmt const& /*node*/) {}

    void binding(frontend::syntax::Binding const& definition);
    void clause(frontend::syntax::Clause const& clause);
    void effects(frontend::syntax::EffectList const& uses);
    void loopBody(frontend::syntax::Clauses const& clauses, Expr const& body);
    // }}}

    // {{{ Types and patterns (LayoutStmt.cpp)
    void type(TypeExpr const& written);
    void innerType(TypeExpr const& inner);
    void annotation(frontend::syntax::TypePtr const& annotated);

    void pattern(Pattern const& pattern) { verbatim(pattern.range); }

    void parameter(frontend::syntax::Parameter const& parameter);
    /// The `own` or `mut` in front of the type of a parameter.
    void passing(frontend::syntax::Passing passing);
    // }}}

    // {{{ Expressions (LayoutExpr.cpp)
    /// Writes an expression where the current line is, on several lines if it does not fit.
    void expression(Expr const& expr);
    /// Writes a condition, which stays on one line if it can.
    void head(Expr const& expr);
    /// Writes what belongs to a `=`, `then`, `->` or the like: on the same line, or indented below.
    void body(Expr const& expr);
    /// Writes a body on the lines below, indented.
    void indentedBody(Expr const& expr);
    /// Writes the statements of a block, or the one expression, each on lines of its own.
    void lines(Expr const& expr);
    void elements(std::string_view open,
                  std::span<frontend::syntax::ExprPtr const> list,
                  std::string_view separator,
                  std::string_view close,
                  std::size_t end);
    void fields(std::span<frontend::syntax::FieldInit const> list);
    void arms(std::span<frontend::syntax::Arm const> list);

    void layout(frontend::syntax::NumberLit const& node, Expr const& expr);
    void layout(frontend::syntax::StringLit const& node, Expr const& expr);
    void layout(frontend::syntax::BoolLit const& node, Expr const& expr);
    void layout(frontend::syntax::UnitLit const& node, Expr const& expr);
    void layout(frontend::syntax::Name const& node, Expr const& expr);

    /// Only in lines of the prompt, which nobody formats.
    void layout(frontend::syntax::BuiltinName const& node, Expr const& expr);
    /// As above.
    void layout(frontend::syntax::WordList const& node, Expr const& expr);

    void layout(frontend::syntax::ValueParameter const& node, Expr const& expr);
    void layout(frontend::syntax::ValueFulfils const& node, Expr const& expr);
    void layout(frontend::syntax::Placeholder const& node, Expr const& expr);
    void layout(frontend::syntax::PlaceholderLambda const& node, Expr const& expr);
    void layout(frontend::syntax::Paren const& node, Expr const& expr);
    void layout(frontend::syntax::Tuple const& node, Expr const& expr);
    void layout(frontend::syntax::List const& node, Expr const& expr);
    void layout(frontend::syntax::Range const& node, Expr const& expr);
    void layout(frontend::syntax::Comprehension const& node, Expr const& expr);
    void layout(frontend::syntax::Record const& node, Expr const& expr);
    void layout(frontend::syntax::Update const& node, Expr const& expr);
    void layout(frontend::syntax::Interpolation const& node, Expr const& expr);
    void layout(frontend::syntax::Unary const& node, Expr const& expr);
    void layout(frontend::syntax::Binary const& node, Expr const& expr);
    void layout(frontend::syntax::Call const& node, Expr const& expr);
    void layout(frontend::syntax::Index const& node, Expr const& expr);
    void layout(frontend::syntax::Field const& node, Expr const& expr);
    void layout(frontend::syntax::Lambda const& node, Expr const& expr);
    void layout(frontend::syntax::If const& node, Expr const& expr);
    void layout(frontend::syntax::Match const& node, Expr const& expr);
    void layout(frontend::syntax::TryWith const& node, Expr const& expr);
    void layout(frontend::syntax::TryFinally const& node, Expr const& expr);
    void layout(frontend::syntax::Lazy const& node, Expr const& expr);
    void layout(frontend::syntax::Seq const& node, Expr const& expr);
    void layout(frontend::syntax::LetIn const& node, Expr const& expr);
    void layout(frontend::syntax::Block const& node, Expr const& expr);
    void layout(frontend::syntax::CommandExpr const& node, Expr const& expr);
    void layout(frontend::syntax::Unreachable const& node, Expr const& expr);

    void layout(frontend::syntax::ErrorExpr const& /*node*/, Expr const& /*expr*/) {}

    // }}}

    // {{{ Commands (LayoutCommand.cpp)
    void stage(frontend::syntax::Stage const& each);
    void argument(frontend::syntax::CommandArgument const& each);
    // }}}

    frontend::SourceLines const& _source;
    frontend::syntax::File const& _file;
    std::set<std::size_t> const& _kept;
    std::vector<Region> _regions;
    std::set<std::size_t> _stringLines; ///< The lines that begin inside of a string.
    std::vector<std::size_t> _dense;    ///< For each place, the characters besides white space before it.
    std::size_t _lineWidth;             ///< The widest a line should be.
    std::size_t _copiedUpTo = 0;        ///< The last line of a region that has been copied.
    std::size_t _verbatimUpTo = 0;      ///< The last line of a statement that has been copied.
    LineWriter _out;
};

} // namespace endo::format
