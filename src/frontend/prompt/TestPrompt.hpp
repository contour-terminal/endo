// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>

#include <deque>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/ModuleCheck.hpp>
#include <frontend/check/TestLowering.hpp>
#include <frontend/check/TestResolver.hpp>
#include <frontend/prompt/PromptCheck.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <typedtree/Text.hpp>

namespace endo::frontend::testing
{

/// Checks lines one after the other, as if somebody types them, and acts as if their parts run.
class PromptRunner
{
  public:
    /// @param ends How the parts end that are not skipped, in order. All others succeed.
    explicit PromptRunner(std::deque<PartEnd> ends = {}): _ends { std::move(ends) } {}

    /// Reads and "runs" a line, part by part.
    /// @param line The line.
    /// @return The text of the trees of its parts, `skipped` for one that does not run; or the messages of
    /// the
    ///         first part with a mistake.
    std::string run(std::string_view line)
    {
        auto text = std::string {};
        auto source = std::string { line };
        auto joiner = syntax::Joiner::Always;
        auto last = PartEnd::Succeeded;
        while (true)
        {
            auto diagnostics = Diagnostics { "" };
            auto parsed = syntax::parseLine(source, scope, diagnostics, joiner);
            REQUIRE_FALSE(parsed.parts.empty());
            auto& part = parsed.parts.front();
            if (parsed.parts.size() == 1 && diagnostics.hasErrors())
                return messages(diagnostics.all() | std::ranges::to<std::vector>());

            auto const isSkipped = (joiner == syntax::Joiner::IfSucceeded && last != PartEnd::Succeeded)
                                   || (joiner == syntax::Joiner::IfFailed && last == PartEnd::Succeeded);
            if (isSkipped)
                text += "skipped\n";
            else if (auto mistakes = runPart(std::move(part), line, last, text); !mistakes.empty())
                return mistakes;
            if (parsed.parts.size() == 1)
                return text;
            source = syntax::sourceFrom(source, parsed.parts[1].range, parsed.hereLines);
            joiner = parsed.parts[1].joiner;
        }
    }

    /// Reads and "runs" a line that has no mistake.
    void define(std::string_view line)
    {
        auto const text = run(line);
        INFO(line << "\n" << text);
        CHECK(text.starts_with("(tree "));
    }

    /// @return What was released since the last call, as `session:1.x` with blanks between them.
    [[nodiscard]] std::string takeReleased()
    {
        auto text = std::string {};
        for (auto const& each: std::exchange(_released, {}))
            text += std::format("{}{}.{}", text.empty() ? "" : " ", each.session, each.name);
        return text;
    }

    PromptScope scope { Catalogue::builtIn() }; ///< The names that the next line sees.
    EffectChecks effects = DefaultEffectChecks; ///< Whether effects are checked.
    std::optional<typedtree::EffectSet>
        lastEffects; ///< What the last part does; nothing if that is not known.

  private:
    /// @return The messages, if the part has a mistake.
    std::string runPart(syntax::LinePart part, std::string_view line, PartEnd& last, std::string& text)
    {
        auto const session = SessionPart { .session = std::format("session:{}", ++_count),
                                           .role = part.role,
                                           .deciding = part.deciding };
        auto checked =
            checkPart(std::move(part.file), line, session, scope, Catalogue::builtIn(), {}, effects);
        if (!checked.tree)
            return messages(checked.diagnostics);
        CHECK(messages(checked.diagnostics).empty());
        lastEffects = checked.typed ? topLevelEffectsOf(*checked.typed) : std::nullopt;
        CHECK(mistakesOf(*checked.tree).empty());
        CHECK(checked.tree->sessionName() == session.session);
        text += typedtree::toText(*checked.tree);

        last = PartEnd::Succeeded;
        if (!_ends.empty())
        {
            last = _ends.front();
            _ends.pop_front();
        }
        // If it fails, none of its values is there, but its functions are if no value stands in front.
        auto counted = std::vector<std::string> {};
        for (auto const& [binding, name]:
             std::views::zip(checked.tree->bindings(), typedtree::exportNamesOf(*checked.tree)))
        {
            if (last != PartEnd::Succeeded && std::holds_alternative<typedtree::Value>(binding.definition))
                break;
            if (name)
                counted.push_back(*name);
        }
        std::ranges::move(
            scope.define(checked.interface, counted, std::move(checked.uses), Layer::Prompt, checked.brought),
            std::back_inserter(_released));
        return {};
    }

    std::deque<PartEnd> _ends;
    std::vector<ReleasedDefinition> _released;
    std::uint32_t _count = 0; ///< How many sessions there were.
};

} // namespace endo::frontend::testing
