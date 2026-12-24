// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/TestLowering.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <typedtree/Effects.hpp>
#include <typedtree/Tree.hpp>

namespace endo::frontend::testing
{

/// How a part ends that a test "runs".
struct End
{
    PartEnd end = PartEnd::Succeeded; ///< How it ends.
    /// Which of its exported names count; nothing for all of them if it succeeds, and none otherwise.
    std::optional<std::vector<std::string>> counted;
    bool isLost = false; ///< Whether the tree could not run at all.
    std::string folder;  ///< The working directory from then on, if it succeeds; empty if it stays.
};

/// A front end over a file system in memory.
struct TestFrontEnd
{
    core::platform::testing::InMemoryFileSystem files;
    std::vector<std::filesystem::path> moduleFolders = {}; ///< The folders for modules.
    EffectChecks checks = DefaultEffectChecks;             ///< Whether effects are checked.
    PromptFrontEnd frontEnd { Catalogue::builtIn(), files, moduleFolders, checks };
    std::string folder = "/";                ///< The working directory.
    std::vector<std::string> modules;        ///< The names of the modules that were given out.
    std::vector<std::string> notices;        ///< What was said about parts that ran.
    std::vector<std::string> sessions;       ///< The names of all trees that were given out.
    std::vector<std::string> released;       ///< What was released, as `session:1.x`.
    std::optional<typedtree::Tree> lastTree; ///< The tree that was given out last.
    std::vector<std::string> effects;        ///< What each part does, or `not known`.

    /// Says that a part has run.
    void finish(PromptPart const& part, End const& end)
    {
        using typedtree::BindingId;
        effects.push_back(part.effects ? typedtree::toString(*part.effects) : "not known");
        auto counted = std::vector<BindingId> {};
        for (auto const& [index, name]: std::views::enumerate(typedtree::exportNamesOf(part.tree)))
            if (name
                && (end.counted ? std::ranges::contains(*end.counted, *name) : end.end == PartEnd::Succeeded))
                counted.push_back(BindingId { static_cast<std::uint32_t>(index) });
        auto const result = end.isLost ? std::nullopt : std::optional { counted };
        for (auto const& each: frontEnd.finished(part.session, result, end.end))
            released.push_back(std::format("{}.{}", each.session, each.name));
    }

    /// Reads a line and "runs" it.
    /// @param line The line.
    /// @param ends How its parts end, in order. All others succeed.
    /// @return For each part that ran its place and that of its end, as `1-3`; or the message if there is an
    ///         error, with `line: ` in front if nothing ran. Separated by `, `.
    std::string run(std::string const& line, std::deque<End> ends = {})
    {
        auto input = frontEnd.readLine(line, folder);
        auto text = std::string {};
        auto const add = [&](std::string const& each) {
            text += std::format("{}{}", text.empty() ? "" : ", ", each);
        };
        if (input.status() != InputStatus::Ready && input.status() != InputStatus::Open)
        {
            for (auto const& diagnostic: input.diagnostics())
                add("line: " + diagnostic.message);
            auto const nothing = input.next(PartEnd::Succeeded, folder);
            CHECK((nothing && !*nothing));
            return text;
        }
        note(input.diagnostics());
        auto last = PartEnd::Succeeded;
        while (true)
        {
            auto part = input.next(last, folder);
            if (!part)
            {
                for (auto const& diagnostic: part.error())
                    add(diagnostic.message);
                last = PartEnd::Failed;
                continue;
            }
            if (!*part)
                return text;
            CHECK(mistakesOf((*part)->tree).empty());
            CHECK((*part)->tree.sessionName() == (*part)->session);
            CHECK_FALSE(std::ranges::contains(sessions, (*part)->session));
            sessions.push_back((*part)->session);
            for (auto const& module: (*part)->modules)
            {
                CHECK(mistakesOf(module).empty());
                modules.emplace_back(module.moduleName());
            }
            note((*part)->notices);
            add(std::format("{}-{}", (*part)->range.column, (*part)->range.endColumn));
            auto end = End {};
            if (!ends.empty())
            {
                end = ends.front();
                ends.pop_front();
            }
            finish(**part, end);
            last = end.end;
            if (last == PartEnd::Succeeded && !end.folder.empty())
                folder = end.folder;
            lastTree = std::move((*part)->tree);
        }
    }

    /// Reads a line and "runs" it.
    /// @return What each of its parts does, separated by `; `, or the message if there is an error.
    std::string effectsOf(std::string const& line)
    {
        effects.clear();
        auto const result = run(line);
        auto text = std::string {};
        for (auto const& each: effects)
            text += std::format("{}{}", text.empty() ? "" : "; ", each);
        return result.contains("line: ") ? result : text;
    }

    /// Remembers what was said, without the places.
    void note(std::span<Diagnostic const> diagnostics)
    {
        for (auto const& diagnostic: diagnostics)
            notices.push_back(diagnostic.message);
    }

    /// @return The type of a name in scope; empty if there is none.
    [[nodiscard]] std::string typeOf(std::string_view name) const
    {
        for (auto const& each: frontEnd.scope().names())
            if (each.name == name)
                return each.type;
        return {};
    }
};

} // namespace endo::frontend::testing
