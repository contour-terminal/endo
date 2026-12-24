// SPDX-License-Identifier: Apache-2.0
#include <shell/completion/CompletionAdapter.hpp>
#include <shell/engine/StrictLineLanguage.hpp>

#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wold-style-cast"
#endif
#include <libunicode/utf8_grapheme_segmenter.h>
#if defined(__clang__)
    #pragma clang diagnostic pop
#endif

#include <algorithm>
#include <iterator>
#include <ranges>
#include <set>
#include <tuple>
#include <utility>

#include <frontend/catalogue/BuiltinCommands.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <ide/Completion.hpp>
#include <ide/Hover.hpp>
#include <ide/WordText.hpp>

namespace endo::engine
{

using core::tui::HighlightCategory;
using core::tui::completer::CompletionItem;
using frontend::HighlightKind;
using frontend::SourceLines;
using frontend::SourcePosition;
using ide::CompletionPlace;
using ide::CompletionSpot;
using ide::WordQuotes;

namespace
{
    /// How likely a name of the source is meant, before its rank and the word so far count.
    constexpr auto NameScore = 100;
    /// What each rank takes away from that.
    constexpr auto RankScore = 5;
    /// The same for a built-in command.
    constexpr auto BuiltinCommandScore = 80;

    [[nodiscard]] HighlightCategory colourOf(HighlightKind kind)
    {
        switch (kind)
        {
            case HighlightKind::Keyword: return HighlightCategory::Keyword;
            case HighlightKind::Number: return HighlightCategory::Number;
            case HighlightKind::String: return HighlightCategory::String;
            case HighlightKind::Operator: return HighlightCategory::Operator;
            case HighlightKind::Variable: return HighlightCategory::Variable;
            case HighlightKind::Function:
            case HighlightKind::Command: return HighlightCategory::Function;
            case HighlightKind::Type: return HighlightCategory::Type;
            case HighlightKind::Case: return HighlightCategory::Constructor;
            case HighlightKind::Comment: return HighlightCategory::Comment;
            case HighlightKind::Option: // the themes have no colour for it
            case HighlightKind::Error:  // it is underlined
                break;
        }
        return HighlightCategory::Default;
    }

    [[nodiscard]] MistakeSeverity severityOf(frontend::Severity severity)
    {
        switch (severity)
        {
            case frontend::Severity::Error: return MistakeSeverity::Error;
            case frontend::Severity::Warning: return MistakeSeverity::Warning;
            case frontend::Severity::Note: break;
        }
        return MistakeSeverity::Note;
    }

    /// @param position A place as the front end counts, from 1.
    /// @return The same as the prompt counts, from 0.
    [[nodiscard]] TextPlace placeOf(SourcePosition position)
    {
        return { .line = static_cast<int>(position.line) - 1,
                 .character = static_cast<int>(position.column) - 1 };
    }

    [[nodiscard]] bool isInCommand(CompletionPlace place)
    {
        return place == CompletionPlace::Program || place == CompletionPlace::Argument
               || place == CompletionPlace::Path;
    }

    /// @param spot A word of a command.
    /// @param candidate What it shall become.
    /// @return What that stands for. A `~` is the home directory only if the user has written it so.
    [[nodiscard]] ide::WordText meantBy(CompletionSpot const& spot, std::string_view candidate)
    {
        auto const isHome = candidate.starts_with('~') && spot.written.starts_with('~');
        return { .text = std::string { candidate },
                 .tilde = isHome ? ide::Tilde::Home : ide::Tilde::Character };
    }

    /// @param quotes Quotes that are open.
    /// @return What closes them.
    [[nodiscard]] std::string_view closingOf(WordQuotes quotes)
    {
        switch (quotes)
        {
            case WordQuotes::None: break;
            case WordQuotes::Single: return "'";
            case WordQuotes::Double:
            case WordQuotes::Interpolated: return "\"";
        }
        return {};
    }

    /// Adds candidates that are not there yet.
    void append(std::vector<CompletionItem>& items, std::vector<CompletionItem> more)
    {
        auto known =
            items | std::views::transform(&CompletionItem::text) | std::ranges::to<std::set<std::string>>();
        for (auto& item: more)
            if (known.insert(item.text).second)
                items.push_back(std::move(item));
    }

    /// @param candidates What the source offers, sorted by rank.
    /// @param prefix The word so far.
    /// @return Those that fit the word.
    [[nodiscard]] std::vector<CompletionItem> fitting(std::vector<ide::Candidate> const& candidates,
                                                      std::string_view prefix)
    {
        auto items = std::vector<CompletionItem> {};
        for (auto const &sameRank:
             candidates | std::views::chunk_by([](auto const& a, auto const& b) { return a.rank == b.rank; }))
        {
            auto shown = std::vector<CompletionCandidate> {};
            for (auto const& each: sameRank)
                shown.push_back({ .text = each.text,
                                  .displayText = each.text,
                                  .description = each.type,
                                  .detail = {},
                                  .kind = CompletionKind::Other });
            append(items, applyFuzzyScoring(shown, prefix, NameScore - (RankScore * sameRank.front().rank)));
        }
        return items;
    }

    /// @param name A name from an earlier command.
    /// @return Whether it can stand at a place.
    [[nodiscard]] bool fits(CompletionPlace place, frontend::VisibleName const& name)
    {
        using frontend::NameKind;
        switch (place)
        {
            case CompletionPlace::Value: return name.kind != NameKind::Type;
            case CompletionPlace::Function: return name.type.contains("->");
            case CompletionPlace::Case: return name.kind == NameKind::Case;
            case CompletionPlace::Type: return name.kind == NameKind::Type || name.kind == NameKind::Module;
            case CompletionPlace::Open: return name.kind == NameKind::Module;
            case CompletionPlace::None:
            case CompletionPlace::Program:
            case CompletionPlace::Argument:
            case CompletionPlace::Path:
            case CompletionPlace::Variable:
            case CompletionPlace::Member:
            case CompletionPlace::Field:
            case CompletionPlace::Import: break;
        }
        return false;
    }

    /// @param names The names from earlier commands.
    /// @param spot A place.
    /// @return Those that can stand there.
    [[nodiscard]] std::vector<ide::Candidate> earlierNames(std::vector<frontend::VisibleName> const& names,
                                                           CompletionSpot const& spot)
    {
        auto candidates = std::vector<ide::Candidate> {};
        if (spot.base.empty())
            for (auto const& name: names)
                if (fits(spot.place, name))
                    candidates.push_back({ .text = name.name,
                                           .kind = ide::CandidateKind::Value,
                                           .type = name.type,
                                           .builtin = {},
                                           .rank = 0 });
        return candidates;
    }

    /// @param prefix The word so far.
    /// @return The commands that Endo implements itself, as far as they fit.
    [[nodiscard]] std::vector<CompletionItem> builtinCommands(std::string_view prefix)
    {
        auto shown = std::vector<CompletionCandidate> {};
        for (auto const& builtin: frontend::BuiltinCommands)
            shown.push_back({ .text = std::string { builtin.name },
                              .displayText = std::string { builtin.name },
                              .description = "built-in command",
                              .detail = {},
                              .kind = CompletionKind::Command });
        return applyFuzzyScoring(shown, prefix, BuiltinCommandScore);
    }
} // namespace

std::vector<HighlightCategory> StrictLineLanguage::coloursOf(std::string_view text)
{
    auto const lines = SourceLines { std::string { text } };
    auto bytes = std::vector(text.size(), HighlightCategory::Default);
    for (auto const& highlight: _reader.look(text).highlights)
    {
        auto const start = lines.offsetOf(frontend::startOf(highlight.range));
        auto const end = lines.offsetOf(frontend::endOf(highlight.range));
        std::ranges::fill(bytes | std::views::take(end) | std::views::drop(start), colourOf(highlight.kind));
    }
    auto colours = std::vector<HighlightCategory> {};
    auto segmenter = unicode::utf8_grapheme_segmenter(text);
    for (auto each = segmenter.begin(); each != segmenter.end(); ++each)
        colours.push_back(bytes[static_cast<std::size_t>(each._clusterStart - text.data())]);
    return colours;
}

std::vector<LineMistake> StrictLineLanguage::mistakesIn(std::string const& text)
{
    auto look = _reader.look(text);
    auto mistakes = std::vector<LineMistake> {};
    if (look.status == frontend::InputStatus::Incomplete)
        return mistakes;
    for (auto& found: look.diagnostics)
    {
        if (!found.file.empty())
            continue; // it is in a module, so it has no place in the line
        mistakes.push_back({ .start = placeOf(frontend::startOf(found.range)),
                             .end = placeOf(frontend::endOf(found.range)),
                             .severity = severityOf(found.severity),
                             .message = std::move(found.message),
                             .suggestions = {} });
        if (!found.hint.empty())
            mistakes.back().suggestions.push_back(std::move(found.hint));
    }
    return mistakes;
}

std::optional<std::string> StrictLineLanguage::describe(std::string const& text, TextPlace place)
{
    auto const position = SourcePosition { .line = static_cast<uint32_t>(place.line) + 1,
                                           .column = static_cast<uint32_t>(place.character) + 1 };
    auto const analysis = _reader.examine(text, position);
    if (!analysis)
        return std::nullopt;
    return ide::hoverAt(*analysis, position).transform(ide::toMarkdown);
}

std::vector<CompletionItem> StrictLineLanguage::complete(std::string_view text, std::size_t cursor)
{
    auto const analysis = find(text, cursor);
    return analysis ? candidatesIn(*analysis, text, cursor, Purpose::List) : std::vector<CompletionItem> {};
}

std::vector<CompletionItem> StrictLineLanguage::candidatesIn(frontend::Analysis const& analysis,
                                                             std::string_view text,
                                                             std::size_t cursor,
                                                             Purpose purpose)
{
    auto const& spot = _found->spot;
    auto const position = SourceLines { std::string { text } }.positionAt(cursor);

    auto items = std::vector<CompletionItem> {};
    auto const addNames = [&](CompletionSpot const& place) {
        append(items, fitting(earlierNames(_reader.names(), place), spot.prefix));
        append(items,
               fitting(ide::candidatesAt(place,
                                         analysis,
                                         _catalogue,
                                         position,
                                         [&](std::string_view folder) { return _reader.modulesIn(folder); }),
                       spot.prefix));
    };
    auto const with = [&](CompletionPlace place) {
        auto other = spot;
        other.place = place;
        return other;
    };
    if (spot.place == CompletionPlace::Program)
    {
        // A word that nothing is known about is read as a program, but it can become any name.
        if (spot.quotes == WordQuotes::None)
            addNames(with(CompletionPlace::Value));
        append(items, builtinCommands(spot.prefix));
    }
    // `open Tools` opens a module if there is one of that name, and otherwise runs the program `open`.
    if (spot.place == CompletionPlace::Argument && spot.command == "open" && spot.arguments.empty())
        addNames(with(CompletionPlace::Open));
    if (isInCommand(spot.place) || spot.place == CompletionPlace::Variable)
        append(items, _words.complete(spot, text, cursor, purpose));
    else
        addNames(spot);
    if (spot.fileNames == ide::FileNames::Possible)
        append(items, _words.complete(with(CompletionPlace::Path), text, cursor, purpose));

    // What starts with the word comes before that in which its letters only occur; that has their places.
    std::ranges::sort(items, {}, [](CompletionItem const& item) {
        return std::tuple { !item.matchPositions.empty(), -item.score, std::string_view { item.text } };
    });
    return items;
}

std::optional<std::string> StrictLineLanguage::suggest(std::string_view text, std::size_t cursor)
{
    if (text.empty())
        return std::nullopt;
    if (auto const line = _words.earlierLine(text))
        return line->substr(text.size());

    // Without a word there is nothing to go on with, and looking for candidates takes time.
    auto const analysis = find(text, cursor);
    auto const& spot = _found->spot;
    if (!analysis || spot.prefix.empty())
        return std::nullopt;
    for (auto const& item: candidatesIn(*analysis, text, cursor, Purpose::Suggestion))
    {
        if (!item.text.starts_with(spot.prefix) || item.text.size() == spot.prefix.size())
            continue;
        auto rest = item.text.substr(spot.prefix.size());
        // It just follows the cursor, so it has to mean the same there.
        if (isInCommand(spot.place)
            && ide::readWord((spot.written + rest).append(closingOf(spot.quotes)))
                   != meantBy(spot, item.text))
            continue;
        return rest;
    }
    return std::nullopt;
}

std::string StrictLineLanguage::wordBefore(std::string_view text, std::size_t cursor)
{
    return spotAt(text, cursor).prefix;
}

EditedLine StrictLineLanguage::inserted(std::string_view text, std::size_t cursor, std::string_view candidate)
{
    auto const& spot = spotAt(text, cursor);
    auto unchanged = EditedLine { .text = std::string { text }, .cursor = cursor };
    if (spot.place == CompletionPlace::None)
        return unchanged;
    auto const lines = SourceLines { std::string { text } };
    auto const start = lines.offsetOf(frontend::startOf(spot.replaced));
    auto const behind = text.substr(lines.offsetOf(frontend::endOf(spot.replaced)));
    auto word = std::string { candidate };
    auto insideOfQuote = std::size_t { 0 };
    if (isInCommand(spot.place) || spot.fileNames == ide::FileNames::Possible)
    {
        auto written = ide::writeWord(meantBy(spot, candidate), spot.quotes);
        if (!written)
            return unchanged; // nothing that can be typed has this name
        word = std::move(written->text);
        // The user goes on in a folder, inside of the quotes. They stay open if nothing follows; otherwise
        // that would become a part of the word.
        if (written->quotes != WordQuotes::None && candidate.ends_with('/'))
        {
            if (behind.empty())
                word.pop_back();
            else
                insideOfQuote = 1;
        }
    }
    else if (spot.place == CompletionPlace::Variable && text.substr(0, start).ends_with("${")
             && !behind.starts_with('}'))
    {
        word += '}';
    }
    auto const end = start + word.size() - insideOfQuote;
    return { .text = std::string { text.substr(0, start) }.append(word).append(behind), .cursor = end };
}

std::optional<frontend::Analysis> StrictLineLanguage::find(std::string_view text, std::size_t cursor)
{
    auto const lines = SourceLines { std::string { text } };
    auto const position = lines.positionAt(cursor);
    auto [spot, analysis] = ide::completionSpotAt(
        lines,
        position,
        [&](std::string withName) { return _reader.examine(std::move(withName), position); },
        frontend::syntax::Dialect::Prompt);
    _found = Found { .text = std::string { text }, .cursor = cursor, .spot = std::move(spot) };
    return std::move(analysis);
}

CompletionSpot const& StrictLineLanguage::spotAt(std::string_view text, std::size_t cursor)
{
    if (!_found || _found->text != text || _found->cursor != cursor)
        std::ignore = find(text, cursor);
    return _found->spot;
}

std::set<std::string> const& StrictLineLanguage::builtinCommandNames() const
{
    static auto const names = [] {
        auto all = std::set<std::string> {};
        for (auto const& command: frontend::BuiltinCommands)
            all.emplace(command.name);
        return all;
    }();
    return names;
}

} // namespace endo::engine
