// SPDX-License-Identifier: Apache-2.0
#include <shell/completion/BuiltinSpecs.hpp>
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
using endo::test::hasCompletion;
using endo::test::makeArgumentContext;
using endo::test::makeOptionContext;

namespace
{

std::set<std::string> namesOf()
{
    auto names = std::set<std::string> {};
    for (auto const& spec: createBuiltinSpecs())
        names.insert(spec.command);
    return names;
}

} // namespace

TEST_CASE("BuiltinSpecs.all_commands_of_the_strict_language")
{
    // Those of the language itself, which no table of commands has.
    auto names = namesOf();
    names.insert({ "exit", "export", "set" });
    auto known = std::set<std::string> {};
    for (auto const& command: frontend::BuiltinCommands)
        known.emplace(command.name);
    CHECK(names == known);
}

TEST_CASE("BuiltinSpecs.options_and_subcommands")
{
    auto const environment = core::platform::testing::TestProcessEnvironment {};
    auto const files = core::platform::testing::InMemoryFileSystem {};
    auto processes = platform::testing::MockProcessProvider {};
    auto const programs = PathCommandIndex { environment, files };
    auto const completer = createCommandSpecCompleter(processes, programs, environment);

    CHECK(hasCompletion(completer->complete(makeOptionContext("cal -", "-", "cal")), "--year"));
    CHECK(hasCompletion(completer->complete(makeOptionContext("which -", "-", "which")), "--all"));
    CHECK(hasCompletion(completer->complete(makeArgumentContext("dirconfig ", "", "dirconfig")), "allow"));
    CHECK(hasCompletion(completer->complete(makeArgumentContext("history ", "", "history")), "search"));
    auto const allow = makeOptionContext("dirconfig allow -", "-", "dirconfig");
    CHECK(hasCompletion(completer->complete(allow), "--yes"));
}
