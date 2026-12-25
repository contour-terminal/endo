// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <format/Verification.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/SourcePosition.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Printer.hpp>

namespace endo::format
{

namespace
{
    /// The operators that can end a line and are written in front of the next one.
    constexpr auto TrailingOperators = std::to_array<std::string_view>({ "|>", "&&", "||" });

    namespace syntax = frontend::syntax;

    /// A comment with its place in the code.
    struct PlacedComment
    {
        std::string text;   ///< What it says, without white space at its end.
        std::size_t before; ///< The characters of code in front of it, besides white space, `;` and `,`,
                            ///< which a line break can replace, and parentheses, which a type can lose.

        bool operator==(PlacedComment const&) const = default;
    };

    /// @return The comments of a file with their places.
    [[nodiscard]] std::vector<PlacedComment> placedComments(std::string_view source, syntax::File const& file)
    {
        auto const lines = frontend::SourceLines { std::string { source } };
        auto comments = std::vector<PlacedComment> {};
        auto code = std::size_t { 0 };
        auto at = std::size_t { 0 };
        for (auto const& comment: file.comments)
        {
            auto const start = lines.offsetOf(frontend::startOf(comment.range));
            code +=
                static_cast<std::size_t>(std::ranges::count_if(source.substr(at, start - at), [](char byte) {
                    return !std::string_view { " \t\r\n;,()" }.contains(byte);
                }));
            auto text = comment.text;
            text.erase(text.find_last_not_of(" \t\r\n") + 1);
            comments.push_back({ .text = std::move(text), .before = code });
            at = lines.offsetOf(frontend::endOf(comment.range));
        }
        return comments;
    }

    /// @return The printed tree, a line for each statement of the top level behind that of `uses`.
    [[nodiscard]] std::vector<std::string> printedLines(syntax::File const& file)
    {
        return syntax::print(file) | std::views::split('\n') | std::ranges::to<std::vector<std::string>>();
    }

    /// @return The index of the statement at the top level that a line of the source belongs to.
    [[nodiscard]] std::size_t statementAt(syntax::File const& file, uint32_t line)
    {
        auto const behind = std::ranges::upper_bound(
            file.statements, line, {}, [](syntax::StmtPtr const& each) { return each->range.line; });
        auto const count = static_cast<std::size_t>(behind - file.statements.begin());
        return count == 0 ? 0 : count - 1;
    }

    /// @return The indices of the statements at which what was written differs from the source, as far as
    ///         one reading tells; none if it does not differ. The number of statements stands for a
    ///         difference that no statement can be named for.
    [[nodiscard]] std::set<std::size_t> differences(std::string_view source,
                                                    syntax::File const& file,
                                                    std::string const& text)
    {
        auto diagnostics = frontend::Diagnostics { file.name };
        auto const again = syntax::parse(text, file.name, diagnostics);

        auto indices = std::set<std::size_t> {};
        auto const expected = printedLines(file);
        auto const found = printedLines(again);
        auto const above = std::size_t { file.uses ? 1U : 0U } + (file.proof ? 1U : 0U);
        auto const statementOf = [&](std::size_t line) {
            return std::min(line < above ? 0 : line - above, file.statements.size());
        };
        if (expected.size() != found.size())
        {
            // Behind the first difference, the lines no longer belong to each other.
            auto const first = std::ranges::mismatch(expected, found).in1;
            indices.insert(statementOf(static_cast<std::size_t>(first - expected.begin())));
            return indices;
        }
        for (auto const line: std::views::iota(std::size_t { 0 }, expected.size()))
            if (expected[line] != found[line])
                indices.insert(statementOf(line));
        if (!indices.empty())
            return indices;

        auto const before = placedComments(source, file);
        auto const after = placedComments(text, again);
        for (auto const index: std::views::iota(std::size_t { 0 }, before.size()))
            if (index >= after.size() || before[index] != after[index])
                indices.insert(statementAt(file, file.comments[index].range.line));
        // The same tree and comments, but it has a mistake.
        if (indices.empty() && (diagnostics.hasErrors() || after.size() != before.size()))
            indices.insert(file.statements.size());
        return indices;
    }

    /// @return The statement to keep next, given one that differs: that one, or one in front of it, whose
    ///         layout can have taken it in. Nothing if all of these are kept already.
    [[nodiscard]] std::optional<std::size_t> nextToKeep(std::set<std::size_t> const& kept,
                                                        std::size_t differs,
                                                        std::size_t count)
    {
        for (auto const index:
             std::views::iota(std::size_t { 0 }, std::min(differs + 1, count)) | std::views::reverse)
            if (!kept.contains(index))
                return index;
        return std::nullopt;
    }

    /// @return Whether a statement has a comment between two words of its code that can have no place in
    /// another
    ///         layout: a `(* … *)` with code behind it on its line, or a comment behind an operator that ends
    ///         a line, which the formatter writes in front of the next one. That is a mistake of nobody.
    [[nodiscard]] bool hasCommentInCode(frontend::SourceLines const& lines,
                                        syntax::File const& file,
                                        syntax::Stmt const& statement)
    {
        auto const first = std::ranges::lower_bound(
            file.comments, statement.range.line, {}, [](syntax::Comment const& each) {
                return each.range.line;
            });
        auto const columnOffset = [&](frontend::SourcePosition position) {
            return lines.offsetOf(position) - lines.offsetOf({ .line = position.line, .column = 1 });
        };
        return std::ranges::any_of(
            std::ranges::subrange { first, file.comments.end() }
                | std::views::take_while(
                    [&](syntax::Comment const& each) { return each.range.line <= statement.range.endLine; }),
            [&](syntax::Comment const& each) {
                if (each.place != syntax::CommentPlace::BehindCode)
                    return false;
                auto code =
                    lines.line(each.range.line).substr(0, columnOffset(frontend::startOf(each.range)));
                code = code.substr(0, code.find_last_not_of(" \t") + 1);
                if (std::ranges::any_of(TrailingOperators,
                                        [&](std::string_view word) { return code.ends_with(word); }))
                    return true;
                if (each.form != syntax::CommentForm::Block)
                    return false;
                auto const rest = lines.line(each.range.endLine);
                auto const end = columnOffset(frontend::endOf(each.range));
                return end < rest.size()
                       && rest.substr(end).find_first_not_of(" \t") != std::string_view::npos;
            });
    }

    /// How often a file is written again before it is left as it is.
    constexpr auto MaxPasses = 4;
} // namespace

std::expected<Formatted, std::string> verified(std::string_view source,
                                               std::string_view fileName,
                                               syntax::File const& file,
                                               Render const& render)
{
    auto kept = std::set<std::size_t> {};
    auto const leftAsItIs = [&] {
        return std::unexpected { std::format(
            "{}: error: formatting would change the program or lose a comment, so the file is left as it is; "
            "this is a mistake of endo format\n",
            fileName) };
    };
    for ([[maybe_unused]] auto const pass: std::views::iota(0, MaxPasses))
    {
        auto text = render(kept);
        auto const differing = differences(source, file, text);
        if (differing.empty())
        {
            auto const lines = frontend::SourceLines { std::string { source } };
            auto faults = std::string {};
            for (auto const index: kept)
                if (!hasCommentInCode(lines, file, *file.statements[index]))
                    faults += std::format(
                        "{}:{}: endo format left this statement as written, since what it made of it reads "
                        "differently; this is a mistake of endo format\n",
                        fileName,
                        file.statements[index]->range.line);
            return Formatted { .text = std::move(text), .faults = std::move(faults) };
        }
        auto isMoreKept = false;
        for (auto const differs: differing)
        {
            if (auto const next = nextToKeep(kept, differs, file.statements.size()))
            {
                kept.insert(*next);
                isMoreKept = true;
            }
        }
        if (!isMoreKept)
            return leftAsItIs();
    }
    return leftAsItIs();
}

} // namespace endo::format
