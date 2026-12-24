// SPDX-License-Identifier: Apache-2.0
#include <shell/engine/Engine.hpp>
#include <shell/engine/StopPlace.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <ranges>
#include <span>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace endo::engine
{

namespace
{
    /// The place in front of the message of an `Error` that leaves a file, as in `/home/init.endo:3:1: `.
    struct PlaceInText
    {
        std::optional<uint32_t> line; ///< Nothing if the text begins with no place.
        std::string_view rest;        ///< The text behind it.
    };

    [[nodiscard]] PlaceInText placeIn(std::string_view text, std::string_view file)
    {
        auto const none = PlaceInText { .line = std::nullopt, .rest = text };
        if (file.empty() || !text.starts_with(file))
            return none;
        auto rest = text.substr(file.size());
        auto numbers = std::array<uint32_t, 2> {};
        for (auto& number: numbers)
        {
            if (!rest.starts_with(':'))
                return none;
            rest.remove_prefix(1);
            auto const [end, error] = std::from_chars(rest.data(), rest.data() + rest.size(), number);
            if (error != std::errc {})
                return none;
            rest.remove_prefix(static_cast<std::size_t>(end - rest.data()));
        }
        constexpr auto Mark = std::string_view { ": " };
        if (!rest.starts_with(Mark))
            return none;
        return { .line = numbers.front(), .rest = rest.substr(Mark.size()) };
    }

    /// The line in which the file says that it has stopped; nothing if it is not known, or in another file.
    [[nodiscard]] std::optional<uint32_t> knownLine(typedtree::Tree const& tree, Outcome const& outcome)
    {
        if (outcome.place)
            return outcome.place->session == tree.sessionName() ? std::optional { outcome.place->range.line }
                                                                : std::nullopt;
        return placeIn(outcome.failure, tree.fileName()).line;
    }

    /// @return Which statements can be the one that did not end, by what was defined before.
    [[nodiscard]] std::pair<std::size_t, std::size_t> boundsOf(typedtree::Tree const& tree,
                                                               Outcome const& outcome)
    {
        auto const& statements = tree.main().statements;
        auto bounds = std::pair { std::size_t { 0 }, statements.size() - 1 };
        for (auto const index: std::views::iota(std::size_t { 0 }, statements.size()))
        {
            auto const* const definition =
                std::get_if<typedtree::InitTopLevelExpr>(&tree.expr(statements[index]).kind);
            if (definition == nullptr)
                continue;
            if (!std::ranges::contains(*outcome.counted, definition->binding))
                return { bounds.first, index };
            bounds.first = std::min(index + 1, statements.size() - 1);
        }
        return bounds;
    }

    /// @param last The last statement that can be the one that did not end.
    /// @return The lines behind it that did not run, or that have a function which does not count.
    [[nodiscard]] std::optional<LineSpan> skippedBehind(typedtree::Tree const& tree,
                                                        Outcome const& outcome,
                                                        std::size_t last)
    {
        auto const& statements = tree.main().statements;
        auto skipped = std::optional<LineSpan> {};
        auto const add = [&](typedtree::SourceRange const& range) {
            if (!skipped)
                skipped = { .first = range.line, .last = range.endLine };
            skipped->first = std::min(skipped->first, range.line);
            skipped->last = std::max(skipped->last, range.endLine);
        };
        for (auto const statement: statements | std::views::drop(last + 1))
            add(tree.expr(statement).range);
        auto const end = tree.expr(statements[last]).range.endLine;
        for (auto const index: std::views::iota(std::size_t { 0 }, tree.bindings().size()))
        {
            auto const& binding = tree.bindings()[index];
            auto const* const function = std::get_if<typedtree::Function>(&binding.definition);
            auto const isMissing =
                binding.outlivesCommand
                && !std::ranges::contains(*outcome.counted,
                                          typedtree::BindingId { static_cast<uint32_t>(index) });
            if (function != nullptr && isMissing && tree.expr(function->body).range.line > end)
                add(tree.expr(function->body).range);
        }
        return skipped;
    }
} // namespace

std::optional<StopPlace> stopPlaceOf(typedtree::Tree const& tree, Outcome const& outcome)
{
    auto const& statements = tree.main().statements;
    if (outcome.kind == Outcome::Kind::Completed || outcome.kind == Outcome::Kind::Exited
        || statements.empty())
        return std::nullopt;
    auto const rangeOf = [&](std::size_t index) -> typedtree::SourceRange const& {
        return tree.expr(statements[index]).range;
    };

    if (!outcome.counted)
        return StopPlace { .at = {},
                           .skipped = LineSpan { .first = rangeOf(0).line,
                                                 .last = rangeOf(statements.size() - 1).endLine },
                           .reason = outcome.kind == Outcome::Kind::Cancelled ? "Ctrl-C" : "",
                           .cause = StopCause::Other };

    auto [first, last] = boundsOf(tree, outcome);
    // A check can also fail in a function that the statement calls, which is somewhere else.
    if (auto const line = knownLine(tree, outcome))
        for (auto const index: std::views::iota(std::size_t { 0 }, statements.size()))
            if (rangeOf(index).line <= *line && *line <= rangeOf(index).endLine)
                first = last = index;

    auto place = StopPlace {
        .at = { .first = rangeOf(first).line, .last = rangeOf(last).line },
        .skipped = std::nullopt,
        .reason = {},
        .cause = outcome.kind == Outcome::Kind::Failed ? StopCause::Failure : StopCause::Other,
    };
    place.skipped = skippedBehind(tree, outcome, last);
    if (outcome.kind == Outcome::Kind::Cancelled)
        place.reason = "Ctrl-C";
    else if (outcome.message.empty())
        place.reason = placeIn(outcome.failure, tree.fileName()).rest;
    return place;
}

std::string describeStop(std::string_view file, StopPlace const& place)
{
    auto const& [first, last] = place.at;
    auto const how = first == 0      ? std::string { "did not start" }
                     : first == last ? std::format("stopped at line {}", first)
                                     : std::format("stopped between lines {} and {}", first, last);
    return std::format("{} {}{}{}", file, how, place.reason.empty() ? "" : ": ", place.reason);
}

std::string describeSkipped(LineSpan const& lines)
{
    return lines.first == lines.last ? std::format("line {} did not run", lines.first)
                                     : std::format("lines {} to {} did not run", lines.first, lines.last);
}

} // namespace endo::engine
