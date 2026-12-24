// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Fixes.hpp>
#include <frontend/syntax/TestCorpus.hpp>
#include <frontend/syntax/TokenCursor.hpp>
#include <ide/CallHierarchy.hpp>
#include <ide/InlayHints.hpp>
#include <ide/Outline.hpp>
#include <ide/Regions.hpp>
#include <ide/Rename.hpp>
#include <ide/SemanticTokens.hpp>
#include <ide/TestAnalysis.hpp>

/// What holds for every program, tried with those of the tests.

using namespace endo::frontend;
using namespace endo::ide;
using endo::ide::testing::Workspace;

namespace
{

void checkOutline(std::span<OutlineEntry const> entries, SourceRange const& around)
{
    for (auto const& each: entries)
    {
        INFO(each.name);
        CHECK(isWritten(each.name));
        CHECK(startOf(around) <= startOf(each.range));
        CHECK(endOf(each.range) <= endOf(around));
        CHECK(startOf(each.range) <= startOf(each.nameRange));
        CHECK(endOf(each.nameRange) <= endOf(each.range));
        checkOutline(each.children, each.range);
    }
}

} // namespace

TEST_CASE("Corpus: tokens, folds, hints and the outline", "[ide][corpus]")
{
    auto workspace = Workspace {};
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        INFO(program.name);
        auto const analysis = workspace.analyzer().analyze("/p/" + program.name, program.source);
        auto const end = analysis.lines().positionAt(program.source.size());
        auto const whole =
            SourceRange { .line = 1, .column = 1, .endLine = end.line, .endColumn = end.column };

        auto last = SourcePosition {};
        for (auto const& token: semanticTokensOf(analysis))
        {
            CHECK(last <= startOf(token.range));
            CHECK(startOf(token.range) < endOf(token.range));
            CHECK(token.range.line == token.range.endLine);
            last = endOf(token.range);
        }
        CHECK(last <= end);
        for (auto const& fold: foldsOf(analysis))
            CHECK((fold.firstLine < fold.lastLine && fold.lastLine <= end.line));
        for (auto const& hint: typeHintsIn(analysis, whole))
            CHECK(!hint.type.empty());
        checkOutline(outlineOf(analysis), whole);
        for (auto const& name: analysis.names())
        {
            auto const ranges = selectionsAt(analysis, startOf(name.range));
            CHECK(ranges.back() == whole);
            for (auto const& [inner, outer]: ranges | std::views::pairwise)
                CHECK((startOf(outer) <= startOf(inner) && endOf(inner) <= endOf(outer) && inner != outer));
        }
    }
}

TEST_CASE("Corpus: a rename there and back changes nothing", "[ide][corpus][rename]")
{
    constexpr auto NewName = std::string_view { "Renamed4711" };
    auto workspace = Workspace {};
    auto done = std::size_t { 0 };
    auto refused = std::string {};
    auto const renamed = [&](Analysis const& analysis, SourcePosition position, std::string_view name) {
        auto const file = ProjectFile { .path = analysis.path(), .analysis = &analysis };
        return rename({ .files = std::span { &file, 1 },
                        .modules = workspace.modules(),
                        .catalogue = Catalogue::builtIn(),
                        .effects = DefaultEffectChecks },
                      0,
                      position,
                      name)
            .transform([&](std::vector<FileEdits> const& edits) {
                auto diagnostic = Diagnostic {};
                for (auto const& each: edits)
                    diagnostic.fix = each.edits;
                return applyFixes(analysis.lines().source(), std::span { &diagnostic, 1 });
            });
    };
    for (auto const& program: syntax::testing::corpus(ENDO_STRICT_TESTS_DIR))
    {
        auto const analysis = workspace.analyzer().analyze("/p/" + program.name, program.source);
        if (std::ranges::contains(analysis.diagnostics(), Severity::Error, &Diagnostic::severity))
            continue;
        // One of each kind is enough, since each needs the whole file to be read twice.
        auto kinds = std::set<SymbolKind> {};
        for (auto const& symbol: analysis.symbols())
        {
            if (!symbol.definition || symbol.definition->file != analysis.path()
                || !renameTargetAt(analysis, startOf(symbol.definition->range))
                || !kinds.insert(symbol.kind).second)
                continue;
            INFO(program.name << ": " << symbol.name);
            auto const place = startOf(symbol.definition->range);
            auto const isCapital = syntax::isCapitalized(symbol.name);
            auto const name = isCapital ? std::string { NewName } : "r" + std::string { NewName.substr(1) };
            auto const there = renamed(analysis, place, name);
            if (!there)
            {
                // The types in conditions are not known, so neither are the fields.
                if (there.error().contains("it is not known"))
                    continue;
                refused += program.name + ": " + symbol.name + ": " + there.error() + "\n";
                continue;
            }
            ++done;
            CHECK(*there != program.source);
            auto const changed = workspace.analyzer().analyze(analysis.path(), *there);
            auto const back = renamed(changed, place, symbol.name);
            REQUIRE(back);
            // A bare name in braces stays written in full.
            if (!there->contains(" = " + name) && !there->contains(name + " = "))
                CHECK(*back == program.source);
        }
    }
    INFO(refused);
    INFO(done);
    CHECK(refused.empty());
    CHECK(done > 500);
}
