// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <ranges>
#include <unordered_set>
#include <utility>

#include <frontend/check/EffectMessages.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::Effect;
    using typedtree::EffectSet;

    /// What does something, behind an `it`.
    struct CausePhrase
    {
        CauseKind kind {};
        std::string_view before;  ///< Stands in front of the name.
        std::string_view behind;  ///< Stands behind it.
        std::string_view unnamed; ///< The whole, if there is no name.
        std::string_view ending;  ///< What may never finish; if empty, that is the name.
    };

    constexpr auto CausePhrases = std::to_array<CausePhrase>({
        { .kind = CauseKind::Call, .before = "calls '", .behind = "'", .unnamed = "calls a function" },
        { .kind = CauseKind::Command, .before = "runs '", .behind = "'", .unnamed = "runs a program" },
        { .kind = CauseKind::Prints, .before = {}, .behind = {}, .unnamed = "prints" },
        { .kind = CauseKind::Redirect, .before = {}, .behind = {}, .unnamed = "writes to a file" },
        { .kind = CauseKind::Pattern, .before = {}, .behind = {}, .unnamed = "reads the names of files" },
        { .kind = CauseKind::Home, .before = {}, .behind = {}, .unnamed = "reads the home folder" },
        { .kind = CauseKind::Property, .before = "uses '", .behind = "'", .unnamed = "uses a property" },
        { .kind = CauseKind::Export,
          .before = "sets the variable '",
          .behind = "'",
          .unnamed = "sets a variable" },
        { .kind = CauseKind::Finishes,
          .before = "closes '",
          .behind = "' at the end of its block",
          .unnamed = "closes a value at the end of its block" },
        { .kind = CauseKind::Ref, .before = "uses the ref '", .behind = "'", .unnamed = "uses a ref" },
        { .kind = CauseKind::Keeps, .before = "keeps '", .behind = "'", .unnamed = "keeps a ref" },
        { .kind = CauseKind::Collected, .before = "builds a '", .behind = "'", .unnamed = "builds a value" },
        { .kind = CauseKind::Variable,
          .before = "uses the variable '",
          .behind = "'",
          .unnamed = "uses a variable" },
        { .kind = CauseKind::Loop, .before = {}, .behind = {}, .unnamed = "has a loop" },
        { .kind = CauseKind::Sequence,
          .before = "goes through a seq with '",
          .behind = "'",
          .unnamed = "goes through a seq",
          .ending = "the seq" },
        { .kind = CauseKind::Recursion,
          .before = "calls '",
          .behind = "', which leads back to it,",
          .unnamed = "calls itself" },
    });

    [[nodiscard]] std::string phraseOf(EffectCause const& cause)
    {
        if (cause.kind == CauseKind::Redirect && cause.effect == Effect::FsRead)
            return "reads from a file";
        auto const& phrase = *std::ranges::find(CausePhrases, cause.kind, &CausePhrase::kind);
        return cause.name.empty() || phrase.before.empty()
                   ? std::string { phrase.unnamed }
                   : std::format("{}{}{}", phrase.before, cause.name, phrase.behind);
    }

    /// @return What may never finish, for the end of a message.
    [[nodiscard]] std::string endlessPart(EffectCause const& cause)
    {
        auto const& phrase = *std::ranges::find(CausePhrases, cause.kind, &CausePhrase::kind);
        if (!phrase.ending.empty())
            return std::string { phrase.ending };
        return cause.name.empty() ? "this" : std::format("'{}'", cause.name);
    }

    /// @param who Who may never finish, with what follows it: `'f' may` or `it may also`.
    [[nodiscard]] std::string endlessMessage(std::string_view who, EffectCause const& cause)
    {
        if (cause.kind == CauseKind::Loop)
            return std::format(
                "{} never finish, since nothing shows that the loop in line {} ends", who, cause.range.line);
        if (cause.kind == CauseKind::Recursion)
            return std::format(
                "{} never finish, since {} and nothing shows that this ends", who, toString(cause));
        return std::format("{} never finish, since {}, and nothing shows that {} ends",
                           who,
                           toString(cause),
                           endlessPart(cause));
    }

    [[nodiscard]] std::size_t countOf(EffectSet effects)
    {
        return static_cast<std::size_t>(std::ranges::count_if(
            typedtree::EffectInfos, [&](auto const& info) { return effects.contains(info.effect); }));
    }

    /// @param all The effects that the reader already knows about.
    /// @param some Those of them that a function uses.
    /// @return The second ones, as the object of a sentence.
    [[nodiscard]] std::string objectFor(EffectSet all, EffectSet some)
    {
        if (some != all)
            return inWords(some);
        return countOf(all) == 1 ? "it" : "them";
    }

    /// Follows effects from function to function.
    /// @param notes Receives a note for each function.
    void follow(EffectReason const& start,
                EffectsOfFile const& effects,
                EffectPlaces const& places,
                std::vector<Diagnostic>& notes)
    {
        auto seen = std::unordered_set<syntax::NodeId> {};
        auto reason = start;
        while (notes.size() < MostNotes && reason.cause.through && seen.insert(*reason.cause.through).second)
        {
            auto const name = places.nameOf(*reason.cause.through);
            auto const body = effects.bodies.find(*reason.cause.through);
            if (name.empty() || body == effects.bodies.end())
                return;
            auto next = reasonsFor(body->second.causes, reason.effects);
            // What it only declares has no cause.
            if (next.empty())
                return;
            if (next.front().isAboutEnding())
            {
                notes.push_back(noteAt(next.front().cause.range,
                                       endlessMessage(std::format("'{}' may", name), next.front().cause)));
            }
            else
            {
                auto const what = objectFor(reason.effects, next.front().effects);
                notes.push_back(
                    noteAt(next.front().cause.range,
                           std::format("'{}' uses {}, since {}", name, what, toString(next.front().cause))));
            }
            reason = std::move(next.front());
        }
    }
} // namespace

std::vector<EffectReason> reasonsFor(std::span<EffectCause const> causes, EffectSet effects)
{
    auto reasons = std::vector<EffectReason> {};
    for (auto const& cause: causes)
    {
        if (!effects.contains(cause.effect))
            continue;
        auto const same = std::ranges::find_if(reasons, [&](EffectReason const& each) {
            return each.cause.kind == cause.kind && each.cause.name == cause.name
                   && each.cause.range == cause.range;
        });
        if (same == reasons.end())
            reasons.push_back({ .effects = { cause.effect }, .cause = cause });
        else
            same->effects = same->effects | EffectSet { cause.effect };
    }
    return reasons;
}

std::string inWords(EffectSet effects)
{
    auto text = std::string {};
    auto left = countOf(effects);
    for (auto const& info: typedtree::EffectInfos)
    {
        if (!effects.contains(info.effect))
            continue;
        --left;
        text += info.name;
        if (left > 0)
            text += left == 1 ? " and " : ", ";
    }
    return text;
}

std::string toString(EffectCause const& cause)
{
    return std::format("it {} in line {}", phraseOf(cause), cause.range.line);
}

Diagnostic noteAt(SourceRange const& range, std::string message)
{
    return {
        .severity = Severity::Note, .message = std::move(message), .file = {}, .range = range, .hint = {}
    };
}

std::string circleMessage(std::string_view who, std::span<std::string const> others)
{
    auto const more = others.size() == 1 ? std::string {} : std::format(" and {} more", others.size() - 1);
    return std::format("{} may never finish, since it{} '{}'{} call each other, and nothing shows that "
                       "this ends",
                       who,
                       others.size() == 1 ? " and" : ",",
                       others.front(),
                       more);
}

std::string messageOf(std::string_view who, EffectReason const& reason)
{
    return reason.isAboutEnding()
               ? endlessMessage(std::format("{} may", who), reason.cause)
               : std::format("{} uses {}, since {}", who, inWords(reason.effects), toString(reason.cause));
}

std::vector<Diagnostic> notesFor(std::span<EffectReason const> reasons,
                                 EffectsOfFile const& effects,
                                 EffectPlaces const& places)
{
    auto notes = std::vector<Diagnostic> {};
    if (reasons.empty())
        return notes;
    // Where the others are named too, no sentence explains this one.
    auto const isListed = [](EffectReason const& reason) {
        return reason.effects.contains(Effect::Diverge) && !reason.isAboutEnding();
    };
    if (auto const listed = std::ranges::find_if(reasons, isListed); listed != reasons.end())
        notes.push_back(noteAt(listed->cause.range, "diverge: it may never finish"));
    follow(reasons.front(), effects, places, notes);
    for (auto const& reason: reasons | std::views::drop(1))
    {
        if (notes.size() >= MostNotes)
            break;
        notes.push_back(noteAt(
            reason.cause.range,
            reason.isAboutEnding()
                ? endlessMessage("it may also", reason.cause)
                : std::format("it also uses {}, since {}", inWords(reason.effects), toString(reason.cause))));
    }
    return notes;
}

} // namespace endo::frontend
