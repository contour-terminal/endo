// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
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
    namespace syntax = frontend::syntax;

    /// A comment with its place in the code.
    struct PlacedComment
    {
        std::string text;   ///< What it says, without white space at its end.
        std::size_t before; ///< The characters of code in front of it, besides white space, `;` and `,`,
                            ///< which a line break can replace.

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
                    return !std::string_view { " \t\r\n;," }.contains(byte);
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

    /// @return The index of the first statement at which what was written differs from the source, or nothing
    ///         if it does not differ.
    [[nodiscard]] std::optional<std::size_t> firstDifference(std::string_view source,
                                                             syntax::File const& file,
                                                             std::string const& text)
    {
        auto diagnostics = frontend::Diagnostics { file.name };
        auto const again = syntax::parse(text, file.name, diagnostics);

        auto const expected = printedLines(file);
        auto const found = printedLines(again);
        auto const [first, second] = std::ranges::mismatch(expected, found);
        if (first != expected.end() || second != found.end())
        {
            auto const line = static_cast<std::size_t>(first - expected.begin());
            auto const above = std::size_t { file.uses ? 1U : 0U };
            return std::min(line < above ? 0 : line - above, file.statements.size());
        }

        auto const before = placedComments(source, file);
        auto const after = placedComments(text, again);
        auto const [lost, other] = std::ranges::mismatch(before, after);
        if (lost != before.end() || other != after.end())
        {
            auto const index = std::min(static_cast<std::size_t>(lost - before.begin()), before.size() - 1);
            return before.empty() ? 0 : statementAt(file, file.comments[index].range.line);
        }

        // The same tree and comments, but it has a mistake: no statement can be named.
        return diagnostics.hasErrors() ? std::optional { file.statements.size() } : std::nullopt;
    }

    /// @return The statement to keep next, given the first one that differs: that one, or one in front of it,
    ///         whose layout can have taken it in. Nothing if all of these are kept already.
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
} // namespace

std::expected<Formatted, std::string> verified(std::string_view source,
                                               std::string_view fileName,
                                               syntax::File const& file,
                                               Render const& render)
{
    auto kept = std::set<std::size_t> {};
    while (true)
    {
        auto text = render(kept);
        auto const differs = firstDifference(source, file, text);
        if (!differs)
        {
            auto faults = std::string {};
            for (auto const index: kept)
                faults += std::format("{}:{}: endo format left this statement as written, since what it made "
                                      "of it reads differently; this is a mistake of endo format\n",
                                      fileName,
                                      file.statements[index]->range.line);
            return Formatted { .text = std::move(text), .faults = std::move(faults) };
        }
        auto const next = nextToKeep(kept, *differs, file.statements.size());
        if (!next)
            return std::unexpected { std::format(
                "{}: error: formatting would change the program or lose a comment, so the file is left as it "
                "is; this is a mistake of endo format\n",
                fileName) };
        kept.insert(*next);
    }
}

} // namespace endo::format
