// SPDX-License-Identifier: Apache-2.0
#include <shell/completion/BuiltinSpecs.hpp>
#include <shell/completion/Completer.hpp>
#include <shell/completion/CompletionTestSupport.hpp>

#include <core/platform/testing/InMemoryFileSystem.hpp>
#include <core/platform/testing/TestProcessEnvironment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include <commands/PromptCommands.hpp>
#include <frontend/catalogue/BuiltinCommands.hpp>
#include <platform/testing/MockProcessProvider.hpp>

using namespace endo;
using commands::Availability;
using endo::test::hasCompletion;
using endo::test::makeArgumentContext;
using endo::test::makeOptionContext;

namespace
{

std::set<std::string> namesOf(Availability language)
{
    auto names = std::set<std::string> {};
    for (auto const& spec: createBuiltinSpecs(language))
        names.insert(spec.command);
    return names;
}

} // namespace

TEST_CASE("BuiltinSpecs.all_commands_of_the_strict_language")
{
    // Those of the language itself, which no table of commands has.
    auto names = namesOf(Availability::StrictLanguage);
    names.insert({ "exit", "export", "set" });
    auto known = std::set<std::string> {};
    for (auto const& command: frontend::BuiltinCommands)
        known.emplace(command.name);
    CHECK(names == known);
}

TEST_CASE("BuiltinSpecs.commands_of_the_language_of_CoreVM")
{
    auto const names = namesOf(Availability::Everywhere);
    CHECK(names.contains("grep"));
    CHECK(names.contains("source"));
    CHECK(names.contains("which"));
    // Its own `ls` and `jobs` are something else.
    CHECK_FALSE(names.contains("ls"));
    CHECK_FALSE(names.contains("jobs"));
}

TEST_CASE("BuiltinSpecs.options_and_subcommands")
{
    auto const environment = core::platform::testing::TestProcessEnvironment {};
    auto const files = core::platform::testing::InMemoryFileSystem {};
    auto processes = platform::testing::MockProcessProvider {};
    auto const programs = PathCommandIndex { environment, files };
    auto const strict =
        createCommandSpecCompleter(processes, programs, environment, Availability::StrictLanguage);
    auto const coreVm =
        createCommandSpecCompleter(processes, programs, environment, Availability::Everywhere);

    for (auto* const completer: { strict.get(), coreVm.get() })
    {
        CHECK(hasCompletion(completer->complete(makeOptionContext("sort -", "-", "sort")), "--reverse"));
        CHECK(hasCompletion(completer->complete(makeOptionContext("which -", "-", "which")), "--all"));
        CHECK(
            hasCompletion(completer->complete(makeArgumentContext("dirconfig ", "", "dirconfig")), "allow"));
        CHECK(hasCompletion(completer->complete(makeArgumentContext("history ", "", "history")), "search"));
    }
    // Only the new shell asks before it trusts a directory config.
    auto const allow = makeOptionContext("dirconfig allow -", "-", "dirconfig");
    CHECK(hasCompletion(strict->complete(allow), "--yes"));
    CHECK_FALSE(hasCompletion(coreVm->complete(allow), "--yes"));
}
